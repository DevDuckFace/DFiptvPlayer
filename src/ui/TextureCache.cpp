#include "ui/TextureCache.h"

#include <algorithm>
#include "core/Http.h"
#include "core/Log.h"
#include "core/Util.h"

#include <windows.h>
#include <wincodec.h>

#include <GLFW/glfw3.h>   // pulls in <GL/gl.h>

// The Windows SDK's gl.h stops at OpenGL 1.1, but every GL 3.3 context we
// create supports this enum; the loader just never declares it.
#ifndef GL_CLAMP_TO_EDGE
#define GL_CLAMP_TO_EDGE 0x812F
#endif

#include <ctime>
#include <fstream>
#include <iterator>
#include <thread>

namespace dfiptv::ui {

namespace {

// One WIC factory per process, created lazily on the first decode.
IWICImagingFactory* wicFactory() {
    static IWICImagingFactory* factory = []() -> IWICImagingFactory* {
        // Each worker thread initialises COM itself; the factory is
        // free-threaded so sharing the pointer is safe.
        // Mantém o COM ligado no processo: sem isto, quando a última thread de
        // imagem terminava, ele era desligado e a fábrica ficava inválida.
        CO_MTA_USAGE_COOKIE cookie{};
        CoIncrementMTAUsage(&cookie);
        IWICImagingFactory* created = nullptr;
        HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                      IID_PPV_ARGS(&created));
        if (FAILED(hr)) {
            LOG_E("cannot create the WIC imaging factory");
            return nullptr;
        }
        return created;
    }();
    return factory;
}

// Small RAII wrapper so the decode path can bail out at any step.
template <typename T>
struct ComPtr {
    T* p = nullptr;
    ~ComPtr() { if (p) p->Release(); }
    T** operator&() { return &p; }
    T*  operator->() const { return p; }
    explicit operator bool() const { return p != nullptr; }
};

} // namespace

bool decodeImage(const std::vector<uint8_t>& encoded, std::vector<uint8_t>& rgbaOut,
                 int& width, int& height) {
    if (encoded.empty()) return false;

    // WIC calls must happen on a COM-initialised thread.
    HRESULT comInit = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    bool needUninit = SUCCEEDED(comInit);

    bool ok = false;
    do {
        IWICImagingFactory* factory = wicFactory();
        if (!factory) break;

        ComPtr<IWICStream> stream;
        if (FAILED(factory->CreateStream(&stream))) break;
        if (FAILED(stream->InitializeFromMemory(const_cast<BYTE*>(encoded.data()),
                                                (DWORD)encoded.size()))) break;

        ComPtr<IWICBitmapDecoder> decoder;
        if (FAILED(factory->CreateDecoderFromStream(stream.p, nullptr,
                                                    WICDecodeMetadataCacheOnLoad, &decoder))) break;

        ComPtr<IWICBitmapFrameDecode> frame;
        if (FAILED(decoder->GetFrame(0, &frame))) break;

        // Normalise whatever pixel format the source uses to straight RGBA8.
        // Logos chegam com até 4000 px para aparecer com 100: reduz antes de converter.
        UINT srcW = 0, srcH = 0;
        if (FAILED(frame->GetSize(&srcW, &srcH)) || srcW == 0 || srcH == 0) break;
        if (srcW > 8192 || srcH > 8192) break;
        IWICBitmapSource* source = frame.p;
        ComPtr<IWICBitmapScaler> scaler;
        constexpr UINT kMaxSide = 400;
        if (srcW > kMaxSide || srcH > kMaxSide) {
            const double k = double(kMaxSide) / double(srcW > srcH ? srcW : srcH);
            const UINT dw = (UINT)(srcW * k) > 0 ? (UINT)(srcW * k) : 1;
            const UINT dh = (UINT)(srcH * k) > 0 ? (UINT)(srcH * k) : 1;
            if (FAILED(factory->CreateBitmapScaler(&scaler))) break;
            if (FAILED(scaler->Initialize(frame.p, dw, dh, WICBitmapInterpolationModeFant))) break;
            source = scaler.p;
        }

        ComPtr<IWICFormatConverter> converter;
        if (FAILED(factory->CreateFormatConverter(&converter))) break;
        if (FAILED(converter->Initialize(source, GUID_WICPixelFormat32bppRGBA,
                                         WICBitmapDitherTypeNone, nullptr, 0.0,
                                         WICBitmapPaletteTypeCustom))) break;

        UINT w = 0, h = 0;
        if (FAILED(converter->GetSize(&w, &h)) || w == 0 || h == 0) break;
        if (w > 4096 || h > 4096) break;   // thumbnails are never this large

        rgbaOut.resize((size_t)w * h * 4);
        if (FAILED(converter->CopyPixels(nullptr, w * 4, (UINT)rgbaOut.size(), rgbaOut.data())))
            break;

        width  = (int)w;
        height = (int)h;
        ok     = true;
    } while (false);

    if (needUninit) CoUninitialize();
    return ok;
}

TextureCache& TextureCache::get() {
    static TextureCache instance;
    return instance;
}

TextureCache::~TextureCache() { clear(); }

ImTextureID TextureCache::lookup(Entry& e, int* outWidth, int* outHeight) {
    e.lastUsed = ImGui::GetFrameCount();
    if (e.failed || e.textureId == 0) return (ImTextureID)0;
    if (outWidth)  *outWidth  = e.width;
    if (outHeight) *outHeight = e.height;
    return (ImTextureID)(intptr_t)e.textureId;
}

// Com o cache cheio, solta o quarto menos usado e nunca o que está na tela.
void TextureCache::evictOld() {
    if (m_entries.size() < kMaxEntries) return;
    std::vector<std::pair<int, std::string>> order;
    order.reserve(m_entries.size());
    const int now = ImGui::GetFrameCount();
    for (const auto& [key, e] : m_entries)
        if (now - e.lastUsed > 5) order.emplace_back(e.lastUsed, key);
    std::sort(order.begin(), order.end());
    const size_t drop = std::min(order.size(), kMaxEntries / 4);
    for (size_t i = 0; i < drop; ++i) {
        auto it = m_entries.find(order[i].second);
        if (it->second.textureId) glDeleteTextures(1, &it->second.textureId);
        m_entries.erase(it);
    }
}

void TextureCache::invalidate(const std::string& key) {
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_entries.find(key);
    if (it == m_entries.end()) return;
    if (it->second.textureId) glDeleteTextures(1, &it->second.textureId);
    m_entries.erase(it);
}

ImTextureID TextureCache::textureFromFileAsync(const std::string& path, int* outWidth, int* outHeight) {
    if (path.empty()) return (ImTextureID)0;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (auto it = m_entries.find(path); it != m_entries.end()) return lookup(it->second, outWidth, outHeight);
        if (m_inFlight.count(path) || m_activeFiles.load() >= kMaxFileLoads) return (ImTextureID)0;
        m_inFlight[path] = true;
    }
    ++m_activeFiles;
    std::thread([this, path]() {
        Decoded result;
        result.url = path;
        std::ifstream file(util::widen(path), std::ios::binary);
        std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        result.failed = bytes.empty() || !decodeImage(bytes, result.pixels, result.width, result.height);
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_completed.push_back(std::move(result));
            m_inFlight.erase(path);
        }
        --m_activeFiles;
    }).detach();
    return (ImTextureID)0;
}

size_t TextureCache::pendingCount() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_inFlight.size();
}

ImTextureID TextureCache::texture(const std::string& url, int* outWidth, int* outHeight) {
    if (url.empty()) return (ImTextureID)0;

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (auto it = m_entries.find(url); it != m_entries.end()) return lookup(it->second, outWidth, outHeight);
        if (m_inFlight.count(url)) return (ImTextureID)0;

        // Throttle so a screenful of new cards does not open 40 connections.
        if (m_activeFetches.load() >= kMaxConcurrent) return (ImTextureID)0;
        m_inFlight[url] = true;
    }

    fetch(url);
    return (ImTextureID)0;
}

void TextureCache::refreshLive() {
    // Wall-clock seconds, kept strictly increasing, so every refresh gets a
    // cache key no earlier one used.
    const uint64_t now = (uint64_t)time(nullptr);
    uint64_t prev = m_liveEpoch.load();
    m_liveEpoch.store(now > prev ? now : prev + 1);
}

ImTextureID TextureCache::liveTexture(const std::string& url, int* outWidth, int* outHeight) {
    if (url.empty()) return (ImTextureID)0;
    if (m_liveEpoch.load() == 0) refreshLive();

    const std::string fresh = url + (url.find('?') == std::string::npos ? "?" : "&") +
                              "dfiptv=" + std::to_string(m_liveEpoch.load());

    if (ImTextureID tex = texture(fresh, outWidth, outHeight)) {
        // The new copy is in: free the one it replaces.
        std::lock_guard<std::mutex> lock(m_mutex);
        std::string& latest = m_liveLatest[url];
        if (latest != fresh) {
            if (auto it = m_entries.find(latest); !latest.empty() && it != m_entries.end()) {
                if (it->second.textureId) glDeleteTextures(1, &it->second.textureId);
                m_entries.erase(it);
            }
            latest = fresh;
        }
        return tex;
    }

    // Still downloading (or the refresh failed): keep the previous picture.
    std::lock_guard<std::mutex> lock(m_mutex);
    auto latest = m_liveLatest.find(url);
    if (latest == m_liveLatest.end()) return (ImTextureID)0;
    auto it = m_entries.find(latest->second);
    if (it == m_entries.end() || it->second.failed || it->second.textureId == 0)
        return (ImTextureID)0;
    if (outWidth)  *outWidth  = it->second.width;
    if (outHeight) *outHeight = it->second.height;
    return (ImTextureID)(intptr_t)it->second.textureId;
}

ImTextureID TextureCache::textureFromFile(const std::string& path, int* outWidth,
                                          int* outHeight) {
    if (path.empty()) return (ImTextureID)0;

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (auto it = m_entries.find(path); it != m_entries.end()) return lookup(it->second, outWidth, outHeight);
    }

    Decoded decoded;
    decoded.url = path;

    std::ifstream file(util::widen(path), std::ios::binary);
    if (file) {
        std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(file)),
                                   std::istreambuf_iterator<char>());
        if (!decodeImage(bytes, decoded.pixels, decoded.width, decoded.height))
            decoded.failed = true;
    } else {
        decoded.failed = true;
        LOG_W("cannot open image " + path);
    }

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_completed.push_back(std::move(decoded));
    }
    // Upload right away so callers get the texture on the very next frame.
    processCompleted();

    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_entries.find(path);
    if (it == m_entries.end() || it->second.failed) return (ImTextureID)0;
    if (outWidth)  *outWidth  = it->second.width;
    if (outHeight) *outHeight = it->second.height;
    return (ImTextureID)(intptr_t)it->second.textureId;
}

void TextureCache::fetch(const std::string& url) {
    ++m_activeFetches;
    std::thread([this, url]() {
        Decoded result;
        result.url = url;

        http::Response response = http::get(url);
        if (response.ok() && !response.body.empty()) {
            std::vector<uint8_t> bytes(response.body.begin(), response.body.end());
            if (!decodeImage(bytes, result.pixels, result.width, result.height))
                result.failed = true;
        } else {
            result.failed = true;
        }

        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_completed.push_back(std::move(result));
            m_inFlight.erase(url);
        }
        --m_activeFetches;
    }).detach();
}

void TextureCache::processCompleted() {
    std::vector<Decoded> ready;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        ready.swap(m_completed);
    }
    if (ready.empty()) return;

    for (Decoded& item : ready) {
        Entry entry;
        if (item.failed || item.pixels.empty()) {
            entry.failed = true;
        } else {
            GLuint id = 0;
            glGenTextures(1, &id);
            glBindTexture(GL_TEXTURE_2D, id);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, item.width, item.height, 0,
                         GL_RGBA, GL_UNSIGNED_BYTE, item.pixels.data());
            // Mipmaps: sem eles, logo reduzido fica serrilhado.
            using GenMipmap = void(APIENTRY*)(GLenum);
            static const auto genMipmap = reinterpret_cast<GenMipmap>(wglGetProcAddress("glGenerateMipmap"));
            if (genMipmap) genMipmap(GL_TEXTURE_2D);
            else glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glBindTexture(GL_TEXTURE_2D, 0);

            entry.textureId = id;
            entry.width     = item.width;
            entry.height    = item.height;
        }

        std::lock_guard<std::mutex> lock(m_mutex);
        evictOld();
        entry.lastUsed = ImGui::GetFrameCount();
        m_entries[item.url] = entry;
    }
}

void TextureCache::clear() {
    std::lock_guard<std::mutex> lock(m_mutex);
    for (auto& [key, value] : m_entries)
        if (value.textureId) glDeleteTextures(1, &value.textureId);
    m_entries.clear();
    m_completed.clear();
    m_liveLatest.clear();
}

} // namespace dfiptv::ui
