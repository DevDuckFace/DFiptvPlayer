#include "player/ThumbnailService.h"
#include "player/VlcPlayer.h"
#include "core/Http.h"
#include "core/Log.h"
#include "core/Util.h"

#include <windows.h>
#include <bcrypt.h>
#include <objbase.h>
#include <propidl.h>
#include <wincodec.h>

#include <vlc/vlc.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cstring>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <map>
#include <mutex>
#include <system_error>
#include <thread>

#pragma comment(lib, "bcrypt")

namespace dfiptv::player {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

namespace {

constexpr int  kMaxCaptures   = 32;
constexpr int  kMaxProbes     = 32;
constexpr auto kPoll          = std::chrono::milliseconds(30);
constexpr auto kFailCooldown  = std::chrono::minutes(10);         // canal morto: nao insiste antes disso
constexpr auto kDarkFrameWait = std::chrono::milliseconds(2000);  // so vem quadro escuro: aceita apos isso
constexpr auto kMaxAge        = std::chrono::hours(24);           // imagem mais velha nao e mostrada
constexpr size_t kMediaBytes   = 1024 * 1024;                     // basta para o primeiro quadro-chave
constexpr int  kMediaTimeoutMs = 6000;
constexpr size_t kMaxReady     = 32;                              // trechos baixados esperando captura
constexpr int  kMaxSlowProbes  = 4;
constexpr int  kSlowProbeTimeoutMs = 10000;                       // segunda chance de quem estourou o tempo
constexpr int  kProbeTimeoutMs = 2500;                            // sondagem inteira, com redirecionamentos

// A sondagem se apresenta como o VLC em uso: ha servidor que so atende players.
const std::string& vlcUserAgent() {
    static const std::string agent = [] {
        const std::string full = libvlc_get_version();               // "3.0.21 Vetinari"
        const std::string number = full.substr(0, full.find(' '));
        return "VLC/" + number + " LibVLC/" + number;
    }();
    return agent;
}


using FileTime = fs::file_time_type;

std::string toUtf8(const fs::path& p) {
    auto u = p.u8string();
    return std::string(reinterpret_cast<const char*>(u.data()), u.size());
}

// Nome de arquivo seguro a partir do id do canal.
std::string safeName(const std::string& id) {
    std::string out = id;
    for (char& c : out)
        if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_')) c = '_';
    return out.empty() ? std::string("_") : out;
}

fs::path finalPath(const std::string& dir, const std::string& id) {
    return fs::path(dir) / (safeName(id) + ".jpg");
}

std::string defaultDir() {
    wchar_t buf[MAX_PATH];
    DWORD n = GetTempPathW(MAX_PATH, buf);
    fs::path base = (n > 0 && n < MAX_PATH) ? fs::path(buf) : fs::path(L"C:\\Temp");
    return toUtf8(base / "DFiptvPlayer" / "thumbs");
}

enum class Outcome { Done, NoVideo, Failed };

} // namespace

struct ThumbnailService::Impl {
    struct Record {
        models::Channel channel;
        std::string     playUrl;                  // o que o VLC abre quando `media` e nulo
        std::shared_ptr<const std::string> media; // trecho do stream ja baixado, para so decodificar
        State           state = State::Pending;
        Priority        priority = Priority::High;
        bool            probed = false;           // ja passou pela sondagem
        bool            slow = false;             // estourou o tempo uma vez: segunda chance, com calma
        uint64_t        gen   = 0;                // identifica o pedido: job de gen antiga e descartado
    };
    struct Image {
        FileTime written;
        unsigned version = 1;
    };

    mutable std::mutex               mutex;
    std::condition_variable          probeCv, captureCv, exitCv;
    std::map<std::string, Record>    records;     // pedidos (por id de canal)
    std::map<std::string, Image>     images;      // JPGs em disco (por nome seguro)
    std::map<std::string, Clock::time_point> cooldown;
    std::deque<std::string>          probeQueue, slowQueue, captureQueue;
    uint64_t                         nextGen = 1;
    unsigned                         nextVersion = 1;

    int  configured = 0;                          // 0 = automatico
    int  playbackLoad = 0;
    int  probing = 0, slowProbing = 0, capturing = 0;
    int  probeThreads = 0, captureThreads = 0;
    int  capturesAlive = 0;                       // threads que ainda podem usar o libVLC
    bool scanned = false;                         // indice de imagens carregado
    bool stopping = false;
    std::atomic<bool> cancelIo{false};            // interrompe os GETs ao encerrar

    std::string dir;
    int         width = 256, height = 144, timeoutSec = 10, noDataMs = 4000, cacheMinutes = 30;

    std::mutex          vlcMutex;
    libvlc_instance_t*  vlc = nullptr;            // unica, compartilhada pelos workers

    // --- com `mutex` na mao ---
    int captureLimit() const {
        if (configured > 0) return configured;
        const int cores = std::max(1u, std::thread::hardware_concurrency());
        if (playbackLoad >= 5) return 1;
        if (playbackLoad >= 1) return std::max(1, cores / 2);
        // A espera e quase toda de rede: num 4 nucleos/8 threads, 24 levaram 48
        // canais a 90% em 8,9 s, contra 13,5 s com 12.
        return std::clamp(cores * 3, 4, 24);
    }
    // Ha sondagem a fazer? A fila lenta so anda quando a normal esvazia, e em poucas
    // vagas: servidor que nao responde seguraria todas.
    bool canProbe() const {
        if (!scanned || probing >= probeLimit() || captureQueue.size() >= kMaxReady) return false;
        return !probeQueue.empty() || (!slowQueue.empty() && slowProbing < kMaxSlowProbes);
    }
    int probeLimit() const { return playbackLoad >= 5 ? 4 : playbackLoad >= 1 ? 12 : kMaxProbes; }

    const Image* image(const std::string& id) const {
        auto it = images.find(safeName(id));
        return it != images.end() && FileTime::clock::now() - it->second.written < kMaxAge ? &it->second
                                                                                          : nullptr;
    }
    bool fresh(const Image* img) const {
        return img && FileTime::clock::now() - img->written < std::chrono::minutes(cacheMinutes);
    }
    bool alive(const std::string& id, uint64_t gen) const {
        if (stopping) return false;
        auto it = records.find(id);
        return it != records.end() && it->second.gen == gen;
    }
    static void push(std::deque<std::string>& queue, const std::string& id, Priority priority) {
        if (priority == Priority::High) queue.push_front(id);   // LIFO: o que acabou de aparecer
        else                            queue.push_back(id);
    }
    void enqueue(const models::Channel& channel, Priority priority) {
        Record& rec  = records[channel.id];
        rec          = Record{};
        rec.channel  = channel;
        rec.priority = priority;
        rec.gen      = nextGen++;
        push(probeQueue, channel.id, priority);
    }
    void forget(const std::string& id) {
        records.erase(id);
        std::erase(probeQueue, id);
        std::erase(slowQueue, id);
        if (std::erase(captureQueue, id) > 0) probeCv.notify_one();   // abriu espaco na fila de prontos
    }
};

namespace {

using Impl  = ThumbnailService::Impl;
using State = ThumbnailService::State;

bool alive(Impl& im, const std::string& id, uint64_t gen) {
    std::lock_guard<std::mutex> lock(im.mutex);
    return im.alive(id, gen);
}

// --- sondagem -------------------------------------------------------------------

// Tudo que e http(s) e baixado aqui, pelo WinHTTP, e o VLC recebe so os bytes.
// Alem de mais rapido, evita abrir dezenas de conexoes TLS do VLC em paralelo:
// o HTTP/2 dele as vezes cifra um buffer invalido e derruba o processo
// (0xC0000005 em libgnutls_plugin, visto com varias miniaturas ao mesmo tempo).

struct Probe {
    enum class Result { Ok, Dead, TimedOut, NoVideo } result = Result::Ok;
    std::string url;      // o que passar ao VLC, se `media` for nulo
    std::shared_ptr<const std::string> media;
    std::string reason;   // para o log, quando nao e Ok
};

http::Response boundedGet(Impl& im, const std::string& url, const models::Channel& ch, int budgetMs, size_t maxBytes) {
    http::Request req;
    req.url            = url;
    req.timeoutMs      = budgetMs;
    req.totalTimeoutMs = budgetMs;
    req.maxBytes       = maxBytes;    // um .ts ao vivo nunca termina
    req.cancel         = &im.cancelIo;
    req.headers["User-Agent"] = ch.userAgent.empty() ? vlcUserAgent() : ch.userAgent;
    if (!ch.referrer.empty()) req.headers["Referer"] = ch.referrer;
    return http::send(req);
}

// Valor de um atributo de #EXT-X-STREAM-INF ("" se ausente), sem as aspas.
std::string hlsAttribute(const std::string& line, const std::string& name) {
    for (size_t pos = line.find(name + "="); pos != std::string::npos; pos = line.find(name + "=", pos + 1)) {
        if (pos > 0 && line[pos - 1] != ',' && line[pos - 1] != ':' && line[pos - 1] != ' ')
            continue;   // AVERAGE-BANDWIDTH nao e BANDWIDTH
        size_t begin = pos + name.size() + 1;
        if (begin < line.size() && line[begin] == '"') {
            const size_t end = line.find('"', begin + 1);
            return line.substr(begin + 1, end == std::string::npos ? end : end - begin - 1);
        }
        const size_t end = line.find(',', begin);
        return line.substr(begin, end == std::string::npos ? end : end - begin);
    }
    return {};
}

// Menor variante com video de um master ("" se nao e master ou nao ha nenhuma).
std::string lowestVariant(const std::string& body, const std::string& baseUrl) {
    std::string best, pendingInf;
    long long bestBandwidth = 0;
    for (std::string line : util::split(body, '\n')) {
        line = util::trim(line);
        if (util::startsWith(line, "#EXT-X-STREAM-INF")) { pendingInf = line; continue; }
        if (line.empty() || line[0] == '#' || pendingInf.empty()) continue;
        const std::string codecs = hlsAttribute(pendingInf, "CODECS");
        const bool audioOnly = hlsAttribute(pendingInf, "RESOLUTION").empty() && !codecs.empty() &&
                               codecs.find("avc") == std::string::npos && codecs.find("hvc") == std::string::npos &&
                               codecs.find("hev") == std::string::npos && codecs.find("av01") == std::string::npos;
        const long long bandwidth = std::atoll(hlsAttribute(pendingInf, "BANDWIDTH").c_str());
        if (!audioOnly && (best.empty() || bandwidth < bestBandwidth)) {
            best = http::resolveRelative(baseUrl, line);
            bestBandwidth = bandwidth;
        }
        pendingInf.clear();
    }
    return best;
}

// O que uma playlist de midia HLS diz sobre o segmento a baixar.
struct Segment {
    std::string url, initUrl;      // initUrl: EXT-X-MAP (fMP4)
    std::string keyUrl;            // AES-128; "" se nao cifrado
    std::array<uint8_t, 16> iv{};
    bool supported = true;         // falso: byte-range, SAMPLE-AES... deixa com o VLC
};

// Escolhe o penultimo segmento: recente o bastante para nao ter expirado, e nao
// o ultimo, que alguns servidores anunciam antes de publicar.
Segment pickSegment(const std::string& body, const std::string& baseUrl) {
    Segment current;
    std::vector<Segment> all;
    unsigned long long sequence = 0;
    bool explicitIv = false;
    for (std::string line : util::split(body, '\n')) {
        line = util::trim(line);
        if (util::startsWith(line, "#EXT-X-MEDIA-SEQUENCE:")) {
            sequence = std::strtoull(line.c_str() + 22, nullptr, 10);
        } else if (util::startsWith(line, "#EXT-X-KEY:")) {
            const std::string method = hlsAttribute(line, "METHOD");
            current.keyUrl = method == "AES-128" ? http::resolveRelative(baseUrl, hlsAttribute(line, "URI")) : "";
            current.supported = method == "NONE" || method == "AES-128";
            const std::string iv = hlsAttribute(line, "IV");
            explicitIv = iv.size() == 34;
            for (size_t i = 0; explicitIv && i < 16; ++i)
                current.iv[i] = static_cast<uint8_t>(std::strtoul(iv.substr(2 + i * 2, 2).c_str(), nullptr, 16));
        } else if (util::startsWith(line, "#EXT-X-MAP:")) {
            current.initUrl = http::resolveRelative(baseUrl, hlsAttribute(line, "URI"));
            if (!hlsAttribute(line, "BYTERANGE").empty()) current.supported = false;
        } else if (util::startsWith(line, "#EXT-X-BYTERANGE")) {
            current.supported = false;
        } else if (!line.empty() && line[0] != '#') {
            Segment segment = current;
            segment.url = http::resolveRelative(baseUrl, line);
            if (!explicitIv)   // sem IV: o numero de sequencia em big-endian
                for (int i = 0; i < 16; ++i)
                    segment.iv[15 - i] = i < 8 ? static_cast<uint8_t>(sequence >> (8 * i)) : 0;
            all.push_back(std::move(segment));
            ++sequence;
        }
    }
    return all.empty() ? Segment{} : all[all.size() >= 2 ? all.size() - 2 : 0];
}

bool decryptAes128(std::string& data, const std::string& key, std::array<uint8_t, 16> iv) {
    data.resize(data.size() / 16 * 16);   // o download pode ter parado no meio de um bloco
    if (key.size() != 16 || data.empty()) return false;
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_KEY_HANDLE handle = nullptr;
    ULONG written = 0;
    const auto bytes = [](std::string& v) { return reinterpret_cast<PUCHAR>(v.data()); };
    std::string keyCopy = key;
    const bool ok =
        BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_AES_ALGORITHM, nullptr, 0) == 0 &&
        BCryptSetProperty(algorithm, BCRYPT_CHAINING_MODE, (PUCHAR)BCRYPT_CHAIN_MODE_CBC,
                          sizeof(BCRYPT_CHAIN_MODE_CBC), 0) == 0 &&
        BCryptGenerateSymmetricKey(algorithm, &handle, nullptr, 0, bytes(keyCopy), 16, 0) == 0 &&
        BCryptDecrypt(handle, bytes(data), (ULONG)data.size(), nullptr, iv.data(), 16, bytes(data),
                      (ULONG)data.size(), &written, 0) == 0;
    if (handle) BCryptDestroyKey(handle);
    if (algorithm) BCryptCloseAlgorithmProvider(algorithm, 0);
    return ok;
}

bool isPlaylist(const std::string& body) { return body.find("#EXTM3U") < 16; }

// Tempo esgotado nao prova que o canal morreu; 404, recusa e DNS provam.
bool timedOut(const http::Response& r) {
    return r.status == 0 && (r.error == "timeout" || r.error.find("win32 12002") != std::string::npos);
}

Probe probe(Impl& im, const models::Channel& ch, int budgetMs) {
    Probe out;
    out.url = ch.url;
    if (!util::startsWith(ch.url, "http://") && !util::startsWith(ch.url, "https://")) return out;

    const auto dead = [&](const http::Response& r, const char* what) {
        out.result = timedOut(r) ? Probe::Result::TimedOut : Probe::Result::Dead;
        out.reason = std::string(what) + (r.status ? "HTTP " + std::to_string(r.status) : r.error);
        return out;
    };
    http::Response list = boundedGet(im, ch.url, ch, budgetMs, kMediaBytes);
    if (!list.ok()) return dead(list, "");

    if (!isPlaylist(list.body)) {
        const auto type = list.headers.find("content-type");
        if (type != list.headers.end() && util::startsWith(util::lower(type->second), "audio/"))
            out.result = Probe::Result::NoVideo;
        else if (list.body.size() > 64 * 1024)   // .ts, .mp4...; o resto (ex.: DASH) fica com o VLC
            out.media = std::make_shared<const std::string>(std::move(list.body));
        return out;
    }

    const std::string variant = lowestVariant(list.body, list.finalUrl.empty() ? ch.url : list.finalUrl);
    if (!variant.empty()) {
        // Muitos canais mortos ainda servem o master; quem da 404 e a variante.
        list = boundedGet(im, variant, ch, budgetMs, kMediaBytes);
        if (!list.ok()) return dead(list, "variante: ");
        out.url = variant;
    }
    const Segment segment = pickSegment(list.body, list.finalUrl.empty() ? out.url : list.finalUrl);
    if (segment.url.empty()) { list.error = "playlist sem segmentos"; list.status = 0; return dead(list, ""); }
    if (!segment.supported) return out;

    // fMP4 cortado no meio nao decodifica bem; TS, sim.
    http::Response media = boundedGet(im, segment.url, ch, std::max(kMediaTimeoutMs, budgetMs),
                                      segment.initUrl.empty() ? kMediaBytes : 4 * kMediaBytes);
    if (!media.ok() || media.body.empty()) return dead(media, "segmento: ");
    if (!segment.keyUrl.empty()) {
        const http::Response key = boundedGet(im, segment.keyUrl, ch, budgetMs, 64);
        if (!key.ok()) return dead(key, "chave: ");
        if (!decryptAes128(media.body, key.body, segment.iv)) return out;
    }
    if (!segment.initUrl.empty()) {
        http::Response init = boundedGet(im, segment.initUrl, ch, budgetMs, kMediaBytes);
        if (!init.ok()) return dead(init, "init: ");
        media.body.insert(0, init.body);
    }
    out.media = std::make_shared<const std::string>(std::move(media.body));
    return out;
}

// --- captura --------------------------------------------------------------------

libvlc_instance_t* ensureVlc(Impl& im) {
    std::lock_guard<std::mutex> lock(im.vlcMutex);
    if (!im.vlc) {
        // Sem janela, sem audio: vout vmem (callbacks), aout dummy.
        const char* args[] = {
            "--intf=dummy", "--no-video-title-show", "--no-osd", "--no-stats",
            "--no-sub-autodetect-file", "--quiet", "--no-audio", "--aout=dummy",
            "--vout=vmem",
        };
        im.vlc = libvlc_new(static_cast<int>(sizeof(args) / sizeof(args[0])), args);
        if (!im.vlc) {
            const char* err = libvlc_errmsg();
            LOG_E(std::string("ThumbnailService: libvlc_new falhou: ") + (err ? err : "?"));
        }
    }
    return im.vlc;
}

// Quadros chegam pelo callback vmem em I420 (YUV 4:2:0 planar). Pitches e linhas
// vem do setup (format callbacks), alinhados, e sao usados na conversao.
struct VmemCtx {
    std::mutex           mutex;
    std::vector<uint8_t> work;     // buffer onde o libVLC decodifica os 3 planos
    std::vector<uint8_t> latest;   // copia do ultimo quadro exibido (buffer inteiro)
    unsigned             pitch[3] = {0, 0, 0};
    unsigned             lines[3] = {0, 0, 0};
    size_t               planeOff[3] = {0, 0, 0};
    size_t               frameBytes = 0;
    unsigned             targetW = 0, targetH = 0;   // tamanho de saida desejado (256x144)
    std::atomic<bool>    ready{false};   // chegou algum quadro
    std::atomic<bool>    good{false};    // ultimo quadro tem conteudo (nao preto)
};

unsigned align(unsigned v, unsigned a) { return (v + a - 1) / a * a; }

// Setup do formato: I420 com pitches e linhas alinhados (32 em largura, 16 em altura).
unsigned formatSetup(void** opaque, char* chroma, unsigned* width, unsigned* height,
                     unsigned* pitches, unsigned* lines) {
    auto* c = static_cast<VmemCtx*>(*opaque);
    // O libVLC propoe o tamanho do video de origem; forca a saida desejada.
    *width  = c->targetW;
    *height = c->targetH;
    const unsigned w = *width, h = *height;
    std::memcpy(chroma, "I420", 4);
    pitches[0] = align(w, 32);
    lines[0]   = align(h, 16);
    pitches[1] = pitches[2] = align(w / 2, 32);
    lines[1] = lines[2] = lines[0] / 2;
    for (int i = 0; i < 3; ++i) { c->pitch[i] = pitches[i]; c->lines[i] = lines[i]; }
    c->planeOff[0] = 0;
    c->planeOff[1] = static_cast<size_t>(c->pitch[0]) * c->lines[0];
    c->planeOff[2] = c->planeOff[1] + static_cast<size_t>(c->pitch[1]) * c->lines[1];
    c->frameBytes  = c->planeOff[2] + static_cast<size_t>(c->pitch[2]) * c->lines[2];
    c->work.assign(c->frameBytes + 4096, 0);
    return 1;   // um picture
}

void formatCleanup(void*) {}

void* vmemLock(void* opaque, void** planes) {
    auto* c = static_cast<VmemCtx*>(opaque);
    for (int i = 0; i < 3; ++i) planes[i] = c->work.data() + c->planeOff[i];
    return nullptr;
}

void vmemUnlock(void*, void*, void* const*) {}

// Amostra a luminancia (plano Y, pitch[0]): so preto absoluto e rejeitado.
bool frameHasContent(const uint8_t* y, unsigned pitch, unsigned lines, unsigned w) {
    unsigned long long sum = 0;
    size_t n = 0;
    for (unsigned r = 0; r < lines; r += 3)
        for (unsigned x = 0; x < w; x += 7) { sum += y[static_cast<size_t>(r) * pitch + x]; ++n; }
    return n > 0 && sum / n > 22;   // preto em range limitado e Y=16
}

void vmemDisplay(void* opaque, void*) {
    auto* c = static_cast<VmemCtx*>(opaque);
    const bool content = frameHasContent(c->work.data(), c->pitch[0], c->lines[0], c->pitch[0]);
    std::lock_guard<std::mutex> lock(c->mutex);
    c->latest.assign(c->work.begin(), c->work.begin() + static_cast<std::ptrdiff_t>(c->frameBytes));
    c->ready = true;
    if (content) c->good = true;
}

// I420 (com pitches do setup) -> BGRA visivel w x h, BT.601.
std::vector<uint8_t> i420ToBgra(const VmemCtx& c, unsigned w, unsigned h) {
    std::vector<uint8_t> out(static_cast<size_t>(w) * h * 4);
    const uint8_t* base = c.latest.data();
    const uint8_t* Y = base + c.planeOff[0];
    const uint8_t* U = base + c.planeOff[1];
    const uint8_t* V = base + c.planeOff[2];
    auto clamp = [](int v) { return static_cast<uint8_t>(v < 0 ? 0 : v > 255 ? 255 : v); };
    for (unsigned y = 0; y < h; ++y) {
        for (unsigned x = 0; x < w; ++x) {
            const int yy = Y[static_cast<size_t>(y) * c.pitch[0] + x];
            const size_t ci = static_cast<size_t>(y / 2) * c.pitch[1] + x / 2;
            const int uu = U[ci] - 128;
            const int vv = V[ci] - 128;
            uint8_t* px = &out[(static_cast<size_t>(y) * w + x) * 4];
            px[0] = clamp(yy + static_cast<int>(1.772f * uu));
            px[1] = clamp(yy - static_cast<int>(0.344f * uu + 0.714f * vv));
            px[2] = clamp(yy + static_cast<int>(1.402f * vv));
            px[3] = 255;
        }
    }
    return out;
}

// Salva BGRA como JPG com qualidade `quality` (0..100) usando WIC.
bool writeJpeg(const std::string& path, const std::vector<uint8_t>& bgra, UINT w, UINT h, int quality) {
    const int wlen = MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, nullptr, 0);
    std::wstring wpath(wlen > 0 ? wlen - 1 : 0, L'\0');
    if (wlen > 1) MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, wpath.data(), wlen);

    IWICImagingFactory*    factory = nullptr;
    IWICBitmap*            bitmap  = nullptr;
    IWICStream*            stream  = nullptr;
    IWICBitmapEncoder*     encoder = nullptr;
    IWICBitmapFrameEncode* frame   = nullptr;
    IPropertyBag2*         props   = nullptr;
    bool ok = false;

    do {
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                    IID_PPV_ARGS(&factory)))) break;
        if (FAILED(factory->CreateBitmapFromMemory(w, h, GUID_WICPixelFormat32bppBGR, w * 4,
                                                   static_cast<UINT>(bgra.size()),
                                                   const_cast<BYTE*>(bgra.data()), &bitmap))) break;
        if (FAILED(factory->CreateStream(&stream))) break;
        if (FAILED(stream->InitializeFromFilename(wpath.c_str(), GENERIC_WRITE))) break;
        if (FAILED(factory->CreateEncoder(GUID_ContainerFormatJpeg, nullptr, &encoder))) break;
        if (FAILED(encoder->Initialize(stream, WICBitmapEncoderNoCache))) break;
        if (FAILED(encoder->CreateNewFrame(&frame, &props))) break;

        PROPBAG2 option{};
        option.pstrName = const_cast<LPOLESTR>(L"ImageQuality");
        VARIANT value;
        VariantInit(&value);
        value.vt = VT_R4;
        value.fltVal = static_cast<float>(quality) / 100.0f;
        props->Write(1, &option, &value);

        if (FAILED(frame->Initialize(props))) break;
        if (FAILED(frame->SetSize(w, h))) break;
        WICPixelFormatGUID fmt = GUID_WICPixelFormat24bppBGR;
        if (FAILED(frame->SetPixelFormat(&fmt))) break;
        if (FAILED(frame->WriteSource(bitmap, nullptr))) break;
        if (FAILED(frame->Commit())) break;
        if (FAILED(encoder->Commit())) break;
        ok = true;
    } while (false);

    if (props)   props->Release();
    if (frame)   frame->Release();
    if (encoder) encoder->Release();
    if (stream)  stream->Release();
    if (bitmap)  bitmap->Release();
    if (factory) factory->Release();
    return ok;
}

// Leitura de um trecho em memoria pelo libVLC (libvlc_media_new_callbacks).
struct MemoryMedia {
    std::shared_ptr<const std::string> data;
    uint64_t pos = 0;
};
int memoryOpen(void* opaque, void** stream, uint64_t* size) {
    auto* m = static_cast<MemoryMedia*>(opaque);
    m->pos = 0;
    *stream = m;
    *size = m->data->size();
    return 0;
}
ssize_t memoryRead(void* stream, unsigned char* buffer, size_t length) {
    auto* m = static_cast<MemoryMedia*>(stream);
    const size_t n = std::min<size_t>(length, m->data->size() - static_cast<size_t>(m->pos));
    std::memcpy(buffer, m->data->data() + m->pos, n);
    m->pos += n;
    return static_cast<ssize_t>(n);
}
int memorySeek(void* stream, uint64_t offset) {
    auto* m = static_cast<MemoryMedia*>(stream);
    if (offset > m->data->size()) return -1;
    m->pos = offset;
    return 0;
}
void memoryClose(void*) {}

// Leitor do VLC para esses bytes, ou "" se o formato nao for reconhecido.
//
// Sempre que possivel ele e dito explicitamente. Sem isso o VLC testa se a midia
// e DASH, abrindo o libxml, e duas aberturas ao mesmo tempo liberam a mesma
// memoria global dele duas vezes: o heap corrompe e o processo cai depois, em
// qualquer lugar. Confirmado com page heap: 4 quedas em 9 rodadas de 7 s.
const char* demuxFor(const std::string& data) {
    const auto at = [&](size_t i) { return i < data.size() ? static_cast<uint8_t>(data[i]) : 0; };
    if (at(0) == 0x47 && at(188) == 0x47) return "ts";
    if (at(4) == 0x47 && at(196) == 0x47) return "ts";   // M2TS, com 4 bytes de tempo
    const std::string box = data.substr(0, 8).size() == 8 ? data.substr(4, 4) : "";
    if (box == "ftyp" || box == "styp" || box == "moov" || box == "moof" || box == "sidx") return "mp4";
    if (at(0) == 0x1A && at(1) == 0x45 && at(2) == 0xDF && at(3) == 0xA3) return "mkv";
    if (at(0) == 0 && at(1) == 0 && at(2) == 1 && at(3) == 0xBA) return "ps";
    if (data.compare(0, 4, "RIFF") == 0) return "avi";
    return "";
}

// Abre o stream no player do worker (reutilizado: so troca a midia), espera o
// primeiro quadro com conteudo e grava o JPG em tmpPath.
// Com `data`, decodifica esse trecho; sem ele, o VLC abre `playUrl` por conta propria.
Outcome capture(Impl& im, const models::Channel& ch, const std::string& playUrl,
                std::shared_ptr<const std::string> data, uint64_t gen,
                const std::string& tmpPath, libvlc_media_player_t*& mp) {
    libvlc_instance_t* vlc = ensureVlc(im);
    if (!vlc) return Outcome::Failed;
    if (!mp) mp = libvlc_media_player_new(vlc);
    if (!mp) return Outcome::Failed;

    const std::string demux = data ? demuxFor(*data) : "";
    // Formato desconhecido pode chegar ao libxml (ver demuxFor): um por vez.
    static std::mutex& unknownFormat = *new std::mutex;
    std::unique_lock<std::mutex> alone(unknownFormat, std::defer_lock);
    if (demux.empty()) alone.lock();

    MemoryMedia memory{std::move(data)};   // vive ate o stop, no fim desta funcao
    libvlc_media_t* media = memory.data
        ? libvlc_media_new_callbacks(vlc, memoryOpen, memoryRead, memorySeek, memoryClose, &memory)
        : libvlc_media_new_location(vlc, playUrl.c_str());
    if (!media) return Outcome::Failed;
    if (!ch.referrer.empty())
        libvlc_media_add_option(media, (":http-referrer=" + ch.referrer).c_str());
    if (!ch.userAgent.empty())
        libvlc_media_add_option(media, (":http-user-agent=" + ch.userAgent).c_str());
    // Qualidade e decodificacao baratas, uma thread de decodificacao por player.
    for (const char* option : {":adaptive-logic=lowest", ":adaptive-maxheight=240", ":network-caching=300",
                               ":no-audio", ":avcodec-hw=none", ":avcodec-skiploopfilter=4",
                               ":avcodec-fast", ":avcodec-threads=1", ":clock-jitter=0"})
        libvlc_media_add_option(media, option);
    if (!memory.data) libvlc_media_add_option(media, VlcPlayer::kNoFalseStart);
    if (!demux.empty()) libvlc_media_add_option(media, (":demux=" + demux).c_str());
    libvlc_media_player_set_media(mp, media);
    libvlc_media_release(media);

    VmemCtx ctx;
    ctx.targetW = static_cast<unsigned>(im.width);
    ctx.targetH = static_cast<unsigned>(im.height);
    libvlc_video_set_format_callbacks(mp, formatSetup, formatCleanup);
    libvlc_video_set_callbacks(mp, vmemLock, vmemUnlock, vmemDisplay, &ctx);

    const auto start = Clock::now();
    Clock::time_point firstFrame{};
    bool playingSeen = false;
    Outcome outcome = Outcome::Failed;
    std::string why;
    libvlc_media_player_play(mp);

    for (;;) {
        std::this_thread::sleep_for(kPoll);
        const auto now = Clock::now();
        if (!alive(im, ch.id, gen)) break;
        const bool haveFrame = ctx.ready.load();
        if (haveFrame && firstFrame == Clock::time_point{}) firstFrame = now;

        // Aceita: quadro com conteudo; ou so vieram escuros por tempo demais.
        if (ctx.good.load() || (haveFrame && now - firstFrame >= kDarkFrameWait)) { outcome = Outcome::Done; break; }

        const libvlc_state_t st = libvlc_media_player_get_state(mp);
        if (st == libvlc_Playing) playingSeen = true;
        const bool ended   = st == libvlc_Error || st == libvlc_Ended;
        // Quem ja toca so o audio merece o prazo inteiro: em TV lenta o video chega depois.
        const bool expired = now - start >= std::chrono::seconds(im.timeoutSec) ||
                             (!haveFrame && !playingSeen && now - start >= std::chrono::milliseconds(im.noDataMs));
        if (!ended && !expired) continue;
        if (haveFrame) outcome = Outcome::Done;
        else if (!ended && playingSeen && libvlc_video_get_track_count(mp) == 0) outcome = Outcome::NoVideo;
        else why = ended ? "erro do VLC" : "nenhum quadro no prazo";
        break;
    }
    // So depois do stop os callbacks param de usar `ctx`.
    libvlc_media_player_stop(mp);
    libvlc_video_set_callbacks(mp, nullptr, nullptr, nullptr, nullptr);

    if (outcome == Outcome::Done) {
        const auto bgra = i420ToBgra(ctx, ctx.targetW, ctx.targetH);
        if (!writeJpeg(tmpPath, bgra, ctx.targetW, ctx.targetH, 70)) {
            outcome = Outcome::Failed;
            why = "falha ao gravar o JPG";
        }
    }
    if (!why.empty()) LOG_W("thumb: " + ch.name + ": " + why);
    return outcome;
}

// --- threads --------------------------------------------------------------------

// Fim de um pedido, com `mutex` na mao.
void finish(Impl& im, const std::string& id, State state) {
    im.records[id].state = state;
    if (state == State::Failed) im.cooldown[id] = Clock::now() + kFailCooldown;
}

// Carrega o indice de imagens uma vez. Ate la ninguem captura, para nao refazer
// o que ja esta em disco.
void scanImages(Impl& im) {
    std::map<std::string, Impl::Image> found;
    std::error_code ec;
    fs::create_directories(im.dir, ec);
    for (fs::directory_iterator it(im.dir, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = toUtf8(it->path().filename());
        if (name.size() <= 4 || name.substr(name.size() - 4) != ".jpg") continue;
        std::error_code entryError;
        const std::string stem = name.substr(0, name.size() - 4);
        if (stem.find('.') != std::string::npos) {   // <id>.<gen>.tmp.jpg de uma execucao interrompida
            fs::remove(it->path(), entryError);
            continue;
        }
        const FileTime written = it->last_write_time(entryError);
        if (!entryError) found[stem] = {written, 1};
    }
    std::lock_guard<std::mutex> lock(im.mutex);
    im.images.merge(found);
    im.nextVersion = 2;
    im.scanned = true;
    im.probeCv.notify_all();
}

void probeLoop(Impl& im) {
    std::unique_lock<std::mutex> lock(im.mutex);
    for (;;) {
        im.probeCv.wait(lock, [&] {
            return im.stopping || im.canProbe();
        });
        if (im.stopping) return;
        const bool slow = im.probeQueue.empty();
        auto& queue = slow ? im.slowQueue : im.probeQueue;
        const std::string id = queue.front();
        queue.pop_front();
        auto it = im.records.find(id);
        if (it == im.records.end() || it->second.state != State::Pending || it->second.probed) continue;
        const uint64_t gen = it->second.gen;
        const models::Channel channel = it->second.channel;
        ++im.probing;
        im.slowProbing += slow;
        lock.unlock();
        const Probe result = probe(im, channel, slow ? kSlowProbeTimeoutMs : kProbeTimeoutMs);
        if (!result.reason.empty() && alive(im, id, gen))
            LOG_W("thumb: " + channel.name + ": " + result.reason +
                  (result.result == Probe::Result::TimedOut && !slow ? " (tenta de novo no fim da fila)" : ""));
        lock.lock();
        --im.probing;
        im.slowProbing -= slow;
        if (im.alive(id, gen)) {
            Impl::Record& rec = im.records[id];
            if (result.result == Probe::Result::Ok) {
                rec.probed  = true;
                rec.playUrl = result.url;
                rec.media   = result.media;
                Impl::push(im.captureQueue, id, rec.priority);
                im.captureCv.notify_one();
            } else if (result.result == Probe::Result::TimedOut && !slow) {
                rec.slow = true;
                im.slowQueue.push_back(id);
            } else {
                finish(im, id, result.result == Probe::Result::NoVideo ? State::NoVideo : State::Failed);
            }
        }
        im.probeCv.notify_one();
    }
}

void captureLoop(Impl& im) {
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);   // WIC
    libvlc_media_player_t* mp = nullptr;                                 // um por thread, reutilizado
    std::unique_lock<std::mutex> lock(im.mutex);
    for (;;) {
        im.captureCv.wait(lock, [&] {
            return im.stopping || (!im.captureQueue.empty() && im.capturing < im.captureLimit());
        });
        if (im.stopping) break;
        const std::string id = im.captureQueue.front();
        im.captureQueue.pop_front();
        auto it = im.records.find(id);
        if (it == im.records.end() || it->second.state != State::Pending || !it->second.probed) continue;
        it->second.state = State::Running;
        const uint64_t gen = it->second.gen;
        const models::Channel channel = it->second.channel;
        const std::string playUrl = it->second.playUrl;
        auto media = std::move(it->second.media);
        ++im.capturing;
        lock.unlock();
        im.probeCv.notify_one();   // abriu espaco na fila de prontos

        // Grava ao lado e renomeia por cima: a imagem antiga vale ate a nova existir.
        const std::string tmp = toUtf8(fs::path(im.dir) / (safeName(id) + "." + std::to_string(gen) + ".tmp.jpg"));
        Outcome outcome = capture(im, channel, playUrl, std::move(media), gen, tmp, mp);
        std::error_code ec;
        if (outcome == Outcome::Done) {
            fs::rename(tmp, finalPath(im.dir, id), ec);
            if (ec) {
                outcome = Outcome::Failed;
                LOG_W("thumb: " + channel.name + ": " + ec.message());
                fs::remove(tmp, ec);
            }
        }

        lock.lock();
        --im.capturing;
        // A imagem vale mesmo que o card tenha saido da tela no meio do caminho.
        if (outcome == Outcome::Done) im.images[safeName(id)] = {FileTime::clock::now(), im.nextVersion++};
        if (im.alive(id, gen))
            finish(im, id, outcome == Outcome::Done ? State::Done
                         : outcome == Outcome::NoVideo ? State::NoVideo : State::Failed);
        im.captureCv.notify_one();
    }
    lock.unlock();
    if (mp) libvlc_media_player_release(mp);
    if (SUCCEEDED(com)) CoUninitialize();
    lock.lock();
    --im.capturesAlive;
    im.exitCv.notify_all();
}

// Threads soltas que seguram o Impl: uma presa na rede nao impede o app de fechar.
void spawn(const std::shared_ptr<Impl>& im, void (*loop)(Impl&)) {
    std::thread([im, loop] { loop(*im); }).detach();
}

// Cria threads so ate o limite em vigor, e acorda quem puder trabalhar.
void ensureThreads(const std::shared_ptr<Impl>& im) {
    while (im->probeThreads < im->probeLimit())     { ++im->probeThreads;   spawn(im, probeLoop); }
    while (im->captureThreads < im->captureLimit()) {
        ++im->captureThreads;
        ++im->capturesAlive;
        spawn(im, captureLoop);
    }
    im->probeCv.notify_all();
    im->captureCv.notify_all();
}

} // namespace

ThumbnailService::ThumbnailService(Options options)
    : m_impl(std::make_shared<Impl>()) {
    m_dir = options.dir.empty() ? defaultDir() : options.dir;
    Impl& im = *m_impl;
    im.dir          = m_dir;
    im.width        = std::max(16, options.width);
    im.height       = std::max(16, options.height);
    im.timeoutSec   = std::max(1, options.timeoutSec);
    im.noDataMs     = std::max(500, options.noDataMs);
    im.cacheMinutes = std::max(0, options.cacheMinutes);
    im.configured   = std::clamp(options.concurrency, 0, kMaxCaptures);

    std::lock_guard<std::mutex> lock(im.mutex);
    spawn(m_impl, scanImages);
}

ThumbnailService::~ThumbnailService() {
    Impl& im = *m_impl;
    std::unique_lock<std::mutex> lock(im.mutex);
    im.stopping = true;
    im.cancelIo = true;
    im.records.clear();
    im.probeCv.notify_all();
    im.captureCv.notify_all();
    // So as capturas importam (usam o libVLC). Uma sondagem presa num GET termina
    // sozinha em ate 2,5 s, ou morre com o processo.
    const bool finished = im.exitCv.wait_for(lock, std::chrono::milliseconds(800),
                                             [&] { return im.capturesAlive == 0; });
    if (finished && im.vlc) libvlc_release(im.vlc);   // se alguem ficou preso, ainda usa a instancia
}

void ThumbnailService::request(const models::Channel& channel) { request(channel, Priority::High); }

void ThumbnailService::request(const models::Channel& channel, Priority priority) {
    if (channel.id.empty() || channel.url.empty()) return;
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    Impl& im = *m_impl;

    auto it = im.records.find(channel.id);
    if (it != im.records.end()) {
        Impl::Record& rec = it->second;
        if (rec.state == State::Running || rec.state == State::NoVideo) return;
        if (rec.state == State::Pending) {
            // Era pre-busca e agora esta na tela: passa para a frente.
            if (priority == Priority::High && rec.priority == Priority::Low) {
                rec.priority = Priority::High;
                if (rec.slow && !rec.probed) return;   // a segunda chance continua sem pressa
                auto& queue = rec.probed ? im.captureQueue : im.probeQueue;
                if (std::erase(queue, channel.id) > 0) queue.push_front(channel.id);
            }
            return;
        }
    }

    const Impl::Image* img = im.image(channel.id);
    if (im.fresh(img)) return;
    if (auto cd = im.cooldown.find(channel.id); cd != im.cooldown.end()) {
        if (Clock::now() < cd->second) return;
        im.cooldown.erase(cd);
    }
    // Ja ha imagem na tela: atualizar pode esperar quem nao tem nenhuma.
    im.enqueue(channel, img ? Priority::Low : priority);
    ensureThreads(m_impl);
}

std::string ThumbnailService::path(const std::string& channelId) const {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    return m_impl->image(channelId) ? toUtf8(finalPath(m_dir, channelId)) : std::string();
}

unsigned ThumbnailService::version(const std::string& channelId) const {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    const Impl::Image* img = m_impl->image(channelId);
    return img ? img->version : 0;
}

ThumbnailService::State ThumbnailService::state(const std::string& channelId) const {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->image(channelId)) return State::Done;
    auto it = m_impl->records.find(channelId);
    // Done sem imagem: ela passou de 24 h ou foi apagada; o proximo request() refaz.
    return it == m_impl->records.end() || it->second.state == State::Done ? State::Pending : it->second.state;
}

void ThumbnailService::refresh(const std::vector<models::Channel>& channels) {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    // De tras para frente: como cada um entra na frente, o primeiro da lista sai primeiro.
    for (auto ch = channels.rbegin(); ch != channels.rend(); ++ch) {
        if (ch->id.empty() || ch->url.empty()) continue;
        m_impl->forget(ch->id);
        m_impl->cooldown.erase(ch->id);
        m_impl->enqueue(*ch, Priority::High);
    }
    ensureThreads(m_impl);
}

void ThumbnailService::cancel(const std::string& channelId) {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    auto it = m_impl->records.find(channelId);
    if (it == m_impl->records.end()) return;
    if (it->second.state == State::Pending || it->second.state == State::Running) m_impl->forget(channelId);
}

void ThumbnailService::cancelAll() {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    m_impl->probeQueue.clear();
    m_impl->slowQueue.clear();
    m_impl->captureQueue.clear();
    std::erase_if(m_impl->records, [](const auto& r) {
        return r.second.state == State::Pending || r.second.state == State::Running;
    });
    m_impl->probeCv.notify_all();
}

void ThumbnailService::clearCache() {
    cancelAll();
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    m_impl->images.clear();
    m_impl->records.clear();
    m_impl->cooldown.clear();
    spawn(m_impl, [](Impl& im) {
        std::error_code ec;
        for (fs::directory_iterator it(im.dir, ec), end; !ec && it != end; it.increment(ec)) {
            std::error_code ignored;
            // Sob o lock: uma captura que terminou agora ja esta no indice e fica.
            std::lock_guard<std::mutex> guard(im.mutex);
            const std::string stem = toUtf8(it->path().stem());
            if (it->path().extension() == ".jpg" && stem.find('.') == std::string::npos && !im.images.count(stem))
                fs::remove(it->path(), ignored);
        }
    });
}

void ThumbnailService::setConcurrency(int n) {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    n = std::clamp(n, 0, kMaxCaptures);
    if (n == m_impl->configured) return;
    m_impl->configured = n;
    ensureThreads(m_impl);
}

int ThumbnailService::concurrency() const {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    return m_impl->captureLimit();
}

void ThumbnailService::setPlaybackLoad(int activeStreams) {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    activeStreams = std::max(0, activeStreams);
    if (activeStreams == m_impl->playbackLoad) return;
    m_impl->playbackLoad = activeStreams;
    ensureThreads(m_impl);
}

} // namespace dfiptv::player
