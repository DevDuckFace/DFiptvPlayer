#include "player/ThumbnailService.h"
#include "core/Log.h"

#include <vlc/vlc.h>

#include <windows.h>
#include <objbase.h>
#include <propidl.h>
#include <wincodec.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstring>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <system_error>
#include <thread>

namespace dfiptv::player {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

namespace {

constexpr int kPoolThreads = 32;         // workers criados; o limite ativo e configuravel (1..32)
constexpr auto kPoll         = std::chrono::milliseconds(50);
constexpr auto kNoVideoAfter = std::chrono::seconds(2);      // tocando sem faixa de video => radio
constexpr auto kFailCooldown = std::chrono::minutes(10);     // canal que falhou nao volta a entrar na fila
constexpr auto kSettle       = std::chrono::milliseconds(5000);   // so aceita quadro preto no prazo final // fallback: aceita quadro preto apos isso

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
        State           state = State::Pending;
        uint64_t        gen   = 0;   // muda em cancel/refresh: jobs com gen antigo sao descartados
    };

    std::mutex                       mutex;
    std::condition_variable          cv;
    std::map<std::string, Record>    records;
    std::deque<std::string>          queue;
    std::map<std::string, Clock::time_point> cooldown;   // canal que falhou: nao reenfileirar ate
    std::vector<std::thread>         workers;
    int                              limit = 12;
    int                              running = 0;
    bool                             stop  = false;

    std::string dir;
    int         width = 256, height = 144, timeoutSec = 5, noDataMs = 2500;

    std::mutex          vlcMutex;
    libvlc_instance_t*  vlc = nullptr;   // unica instancia do servico, compartilhada pelos workers
};

namespace {

// Ainda vale para este job? (servico parando, ou canal cancelado/refeito)
bool alive(ThumbnailService::Impl& im, const std::string& id, uint64_t gen) {
    std::lock_guard<std::mutex> lock(im.mutex);
    if (im.stop) return false;
    auto it = im.records.find(id);
    return it != im.records.end() && it->second.gen == gen;
}

libvlc_instance_t* ensureVlc(ThumbnailService::Impl& im) {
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
    return n > 0 && sum / n > 22;   // preto em range limitado e Y=16   // abaixo disso e preto (fade-in escuro conta como valido no deadline)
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

// Abre o stream no player do worker (reutilizado: so troca a midia), espera o
// primeiro quadro com conteudo e grava o JPG em tmpPath.
Outcome capture(ThumbnailService::Impl& im, const models::Channel& ch, uint64_t gen,
                const std::string& tmpPath, libvlc_media_player_t*& mp) {
    libvlc_instance_t* vlc = ensureVlc(im);
    if (!vlc) return Outcome::Failed;
    if (!mp) {
        mp = libvlc_media_player_new(vlc);
        if (!mp) { LOG_W("thumb: libvlc_media_player_new falhou"); return Outcome::Failed; }
    }

    libvlc_media_t* media = libvlc_media_new_location(vlc, ch.url.c_str());
    if (!media) return Outcome::Failed;
    if (!ch.referrer.empty())
        libvlc_media_add_option(media, (":http-referrer=" + ch.referrer).c_str());
    if (!ch.userAgent.empty())
        libvlc_media_add_option(media, (":http-user-agent=" + ch.userAgent).c_str());
    // Qualidade e decodificacao baratas: 240p, sem audio/legenda, buffer curto,
    // filtro de loop simplificado e uma thread de decodificacao por player.
    libvlc_media_add_option(media, ":adaptive-logic=lowest");
    libvlc_media_add_option(media, ":adaptive-maxheight=240");
    libvlc_media_add_option(media, ":network-caching=300");
    libvlc_media_add_option(media, ":no-audio");
    libvlc_media_add_option(media, ":no-sub-autodetect-file");
    libvlc_media_add_option(media, ":no-video-title-show");
    libvlc_media_add_option(media, ":avcodec-hw=none");
    libvlc_media_add_option(media, ":avcodec-skiploopfilter=4");
    libvlc_media_add_option(media, ":avcodec-fast");
    libvlc_media_add_option(media, ":avcodec-threads=1");
    libvlc_media_add_option(media, ":clock-jitter=0");

    // Reaproveitamento limpo: para a midia anterior e espera o estado parado
    // antes de trocar a midia (set_media em player tocando deixa estado sujo).
    libvlc_media_player_stop(mp);
    for (int i = 0; i < 40; ++i) {
        const libvlc_state_t prev = libvlc_media_player_get_state(mp);
        if (prev == libvlc_Stopped || prev == libvlc_NothingSpecial || prev == libvlc_Error) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    libvlc_media_player_set_media(mp, media);
    libvlc_media_release(media);

    VmemCtx ctx;
    // Formato via callbacks: o libVLC pede I420 e recebe os pitches alinhados.
    ctx.targetW = static_cast<unsigned>(im.width);
    ctx.targetH = static_cast<unsigned>(im.height);
    libvlc_video_set_format_callbacks(mp, formatSetup, formatCleanup);
    libvlc_video_set_callbacks(mp, vmemLock, vmemUnlock, vmemDisplay, &ctx);

    // Para o player, desliga os callbacks (o ctx sai de escopo) e libera o decoder.
    auto cleanup = [&]() {
        libvlc_media_player_stop(mp);
        libvlc_video_set_callbacks(mp, nullptr, nullptr, nullptr, nullptr);
    };

    const auto start = Clock::now();
    const auto deadline = start + std::chrono::seconds(im.timeoutSec);
    libvlc_media_player_play(mp);

    Clock::time_point playingSince{};
    bool playingSeen = false;

    for (;;) {
        const auto now = Clock::now();
        if (!alive(im, ch.id, gen)) { LOG_W("thumb fail 1 (cancelado/refeito): " + ch.name); cleanup(); return Outcome::Failed; }
        // No prazo final: aceita o ultimo quadro que chegou (mesmo sem conteudo) em vez de descartar.
        if (now >= deadline) {
            if (ctx.ready.load()) { LOG_W("thumb deadline: aceito ultimo quadro de " + ch.name); break; }
            // Radio: tocando e sem faixa de video no fim da espera. Decidir antes marcava TV lenta como radio.
            const bool radio = playingSeen && libvlc_video_get_track_count(mp) == 0;
            LOG_W(std::string(radio ? "thumb novideo (radio)" : "thumb fail 4 (timeout sem quadro)") + ": " + ch.name);
            cleanup();
            return radio ? Outcome::NoVideo : Outcome::Failed;
        }

        // Nenhum quadro em 2,5 s: stream lento ou morto. Descarta.
        if (!ctx.ready.load() && now - start >= std::chrono::milliseconds(im.noDataMs)) {
            const bool radio = playingSeen && libvlc_video_get_track_count(mp) == 0;
            LOG_W(std::string(radio ? "thumb novideo (radio)" : "thumb fail 2 (sem dados em " + std::to_string(im.noDataMs) + " ms)") + ": " + ch.name);
            cleanup();
            return radio ? Outcome::NoVideo : Outcome::Failed;
        }

        const libvlc_state_t st = libvlc_media_player_get_state(mp);
        if (st == libvlc_Error || st == libvlc_Ended) { LOG_W("thumb fail 3 (erro do VLC, estado " + std::to_string((int)st) + "): " + ch.name); cleanup(); return Outcome::Failed; }

        if (st == libvlc_Playing && !playingSeen) { playingSeen = true; playingSince = now; }
        // Quadro com conteudo: pronto. Se so vierem quadros pretos, aceita o ultimo apos 1,5 s.
        if (ctx.good.load() || (ctx.ready.load() && now - start >= kSettle)) break;
        std::this_thread::sleep_for(kPoll);
    }

    std::vector<uint8_t> frame;
    {
        std::lock_guard<std::mutex> lock(ctx.mutex);
        frame = ctx.latest;
    }
    cleanup();
    if (frame.size() < ctx.frameBytes) return Outcome::Failed;
    const std::vector<uint8_t> bgra = i420ToBgra(ctx, static_cast<unsigned>(im.width), static_cast<unsigned>(im.height));
    if (!writeJpeg(tmpPath, bgra, static_cast<UINT>(im.width), static_cast<UINT>(im.height), 70)) {
        LOG_W("thumb: falha ao gravar JPG de " + ch.name);
        return Outcome::Failed;
    }
    return Outcome::Done;
}

void workerLoop(ThumbnailService::Impl& im) {
    // WIC (JPG) precisa de COM neste thread.
    const HRESULT comResult = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    struct ComGuard {
        bool active;
        ~ComGuard() { if (active) CoUninitialize(); }
    } comGuard{SUCCEEDED(comResult)};

    // Um player por worker, reutilizado entre canais (so troca a midia).
    libvlc_media_player_t* mp = nullptr;

    for (;;) {
        std::unique_lock<std::mutex> lock(im.mutex);
        im.cv.wait(lock, [&] {
            return im.stop || (!im.queue.empty() && im.running < im.limit);
        });
        if (im.stop) break;

        const std::string id = im.queue.front();
        im.queue.pop_front();
        auto it = im.records.find(id);
        if (it == im.records.end() || it->second.state != ThumbnailService::State::Pending)
            continue;   // duplicado na fila, cancelado ou ja em andamento

        it->second.state = ThumbnailService::State::Running;
        const uint64_t gen = it->second.gen;
        const models::Channel channel = it->second.channel;
        ++im.running;
        lock.unlock();

        // Snapshot em arquivo temporario proprio do job; so vira o final se ainda valer.
        const std::string tmp = toUtf8(fs::path(im.dir) /
            (safeName(id) + "." + std::to_string(gen) + ".tmp.jpg"));
        const Outcome outcome = capture(im, channel, gen, tmp, mp);

        lock.lock();
        --im.running;
        auto rec = im.records.find(id);
        const bool current = !im.stop && rec != im.records.end() && rec->second.gen == gen;
        if (current && outcome == Outcome::Done) {
            std::error_code ec;
            fs::rename(tmp, finalPath(im.dir, id), ec);
            rec->second.state = ec ? ThumbnailService::State::Failed : ThumbnailService::State::Done;
        } else if (current && outcome == Outcome::NoVideo) {
            rec->second.state = ThumbnailService::State::NoVideo;
        } else if (current) {
            rec->second.state = ThumbnailService::State::Failed;
            im.cooldown[id] = Clock::now() + kFailCooldown;   // falha real: nao reenfileirar logo
        }
        if (!current || outcome != Outcome::Done) {
            std::error_code ec;
            fs::remove(tmp, ec);
        }
        im.cv.notify_all();
    }

    // Libera o player deste worker antes de sair (a instancia e liberada pelo destrutor).
    if (mp) libvlc_media_player_release(mp);
}

} // namespace

ThumbnailService::ThumbnailService(Options options)
    : m_impl(std::make_unique<Impl>()) {
    m_dir = options.dir.empty() ? defaultDir() : options.dir;
    std::error_code ec;
    fs::create_directories(m_dir, ec);
    m_impl->dir        = m_dir;
    m_impl->width      = std::max(16, options.width);
    m_impl->height     = std::max(16, options.height);
    m_impl->timeoutSec = std::max(1, options.timeoutSec);
    m_impl->noDataMs   = std::max(500, options.noDataMs);
    m_impl->limit      = std::clamp(options.concurrency, 1, kPoolThreads);
    m_cacheMinutes     = std::max(0, options.cacheMinutes);

    for (int i = 0; i < kPoolThreads; ++i)
        m_impl->workers.emplace_back(workerLoop, std::ref(*m_impl));
}

ThumbnailService::~ThumbnailService() {
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        m_impl->stop = true;
        m_impl->queue.clear();
        for (auto& [id, rec] : m_impl->records) {
            ++rec.gen;   // jobs em andamento abortam no proximo poll
            if (rec.state == State::Pending || rec.state == State::Running)
                rec.state = State::Failed;
        }
    }
    m_impl->cv.notify_all();
    for (auto& t : m_impl->workers)
        if (t.joinable()) t.join();
    if (m_impl->vlc) {
        libvlc_release(m_impl->vlc);
        m_impl->vlc = nullptr;
    }
}

void ThumbnailService::request(const models::Channel& channel) {
    request(channel, Priority::High);
}

void ThumbnailService::request(const models::Channel& channel, Priority priority) {
    // Cache por arquivo: miniatura recente e reutilizada sem recapturar.
    {
        const fs::path fp = finalPath(m_dir, channel.id);
        std::error_code ec;
        if (fs::exists(fp, ec) && !ec) {
            const auto age = fs::file_time_type::clock::now() - fs::last_write_time(fp, ec);
            if (!ec && age < std::chrono::minutes(m_cacheMinutes)) {
                std::lock_guard<std::mutex> lock(m_impl->mutex);
                auto cached = m_impl->records.find(channel.id);
                if (cached == m_impl->records.end()) {
                    Impl::Record rec;
                    rec.channel = channel;
                    rec.state   = State::Done;
                    m_impl->records.emplace(channel.id, std::move(rec));
                } else if (cached->second.state != State::Running) {
                    cached->second.state = State::Done;
                }
                return;
            }
        }
    }

    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->stop || channel.id.empty() || channel.url.empty()) return;

    // Canal que falhou recentemente: nao entra de novo na fila.
    auto cd = m_impl->cooldown.find(channel.id);
    if (cd != m_impl->cooldown.end()) {
        if (Clock::now() < cd->second) return;
        m_impl->cooldown.erase(cd);
    }

    auto it = m_impl->records.find(channel.id);
    if (it != m_impl->records.end()) {
        const State st = it->second.state;
        if (st == State::Pending || st == State::Running || st == State::NoVideo) return;
        if (st == State::Done && fs::exists(finalPath(m_dir, channel.id))) return;
        it->second.channel = channel;
        it->second.state   = State::Pending;
        ++it->second.gen;
    } else {
        Impl::Record rec;
        rec.channel = channel;
        m_impl->records.emplace(channel.id, std::move(rec));
    }
    if (priority == Priority::High) m_impl->queue.push_front(channel.id);  // LIFO: visivel agora
    else                            m_impl->queue.push_back(channel.id);   // pre-busca
    m_impl->cv.notify_all();
}

std::string ThumbnailService::path(const std::string& channelId) const {
    const fs::path p = finalPath(m_dir, channelId);
    std::error_code ec;
    return fs::exists(p, ec) ? toUtf8(p) : std::string();
}

ThumbnailService::State ThumbnailService::state(const std::string& channelId) const {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    auto it = m_impl->records.find(channelId);
    return it == m_impl->records.end() ? State::Pending : it->second.state;
}

void ThumbnailService::refresh(const std::vector<models::Channel>& channels) {
    for (const auto& ch : channels) {
        if (ch.id.empty() || ch.url.empty()) continue;
        std::error_code ec;
        fs::remove(finalPath(m_dir, ch.id), ec);

        std::lock_guard<std::mutex> lock(m_impl->mutex);
        if (m_impl->stop) return;
        m_impl->cooldown.erase(ch.id);   // refresh explicito ignora a quarentena
        auto it = m_impl->records.find(ch.id);
        if (it != m_impl->records.end()) {
            it->second.channel = ch;
            it->second.state   = State::Pending;
            ++it->second.gen;    // descarta qualquer job anterior
        } else {
            Impl::Record rec;
            rec.channel = ch;
            m_impl->records.emplace(ch.id, std::move(rec));
        }
        m_impl->queue.push_front(ch.id);
    }
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    m_impl->cv.notify_all();
}

void ThumbnailService::cancel(const std::string& channelId) {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    auto it = m_impl->records.find(channelId);
    if (it == m_impl->records.end()) return;
    if (it->second.state != State::Pending && it->second.state != State::Running) return;
    ++it->second.gen;                 // job em andamento aborta no proximo poll
    it->second.state = State::Failed;
    std::erase(m_impl->queue, channelId);
    m_impl->cv.notify_all();
}

void ThumbnailService::cancelAll() {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    m_impl->queue.clear();
    for (auto& [id, rec] : m_impl->records) {
        if (rec.state == State::Pending || rec.state == State::Running) {
            ++rec.gen;
            rec.state = State::Failed;
        }
    }
    m_impl->cv.notify_all();
}

void ThumbnailService::setConcurrency(int n) {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    m_impl->limit = std::clamp(n, 1, kPoolThreads);
    m_impl->cv.notify_all();
}

int ThumbnailService::concurrency() const {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    return m_impl->limit;
}

} // namespace dfiptv::player






