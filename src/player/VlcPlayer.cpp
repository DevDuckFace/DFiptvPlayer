#include "player/VlcPlayer.h"
#include "core/I18n.h"
#include "core/Log.h"

#include <vlc/vlc.h>

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <condition_variable>
#include <deque>
#include <map>
#include <set>
#include <mutex>
#include <thread>

namespace dfiptv::player {

using State = VlcPlayer::State;

struct VlcPlayer::Core {
    // --- pedidos (protegidos por `mutex`) ---
    std::mutex              mutex;
    std::condition_variable cv;
    bool                    wake = false;       // ha algo novo para o worker olhar
    bool                    quit = false;
    enum class Cmd { None, Play, Stop } cmd = Cmd::None;
    std::string             url;
    Options                 options;
    int                     pause = -1;         // -1 nada, 0 continuar, 1 pausar
    int                     volume = 80;
    bool                    wantAudio = true;
    bool                    wantVideo = true;
    std::deque<std::string> logs;
    std::string             lastError;
    void*                   hwnd = nullptr;

    // --- estado (protegido por `stateMutex`; nunca chamar libvlc com ele) ---
    // Enquanto `ignoreEvents`, os eventos sao do stream antigo e nao valem: vai de
    // play()/stop() na UI ate o worker de fato iniciar a midia nova.
    mutable std::mutex stateMutex;
    State              state = State::Idle;
    bool               ignoreEvents = true;
    bool               hasVideo = false, playing = false, audioOff = true, gpu = false;
    int                audioTracks = 0, outputVolume = -1, videoHeight = 0;

    std::atomic<bool> executing{false};
    std::atomic<bool> done{false};
    std::atomic<bool> initFailed{false};

    // --- so o worker ---
    libvlc_media_player_t* mp = nullptr;
    bool                   active = false;      // ha midia tocando/abrindo
    int                    savedVideo = -1;
    std::string            title;
    int                    lastGpu = -1;
    int                    loggedGpu = -1;      // -1 = ainda nao foi para o log
    const unsigned         serial = nextSerial();

    static unsigned nextSerial() { static std::atomic<unsigned> n{0}; return ++n; }

    void poke() {
        { std::lock_guard<std::mutex> lock(mutex); wake = true; }
        cv.notify_one();
    }
    void resetSnapshotLocked() {
        hasVideo = playing = gpu = false;
        audioOff = true;
        audioTracks = videoHeight = 0;
        outputVolume = -1;
    }

    void run();
    bool init();
    void execPlay(const std::string& playUrl, const Options& opts);
    void execStop();
    void applyVideoTrack(bool video);
    void refresh(bool audible, int wantedVolume, bool videoWanted);
};

namespace {

std::mutex                         g_refusalMutex;
std::deque<VlcPlayer::TlsRefusal>  g_refusals;         // as ultimas kMaxRefusals
std::atomic<unsigned>              g_refusalCount{0};
constexpr size_t                   kMaxRefusals = 256;

// Quais players decodificam na placa. O libVLC 3 nao diz; so o log dele. O decodificador
// nasce na thread de entrada do player, que os eventos identificam (t_player), e dai em
// diante as mensagens dele trazem o mesmo objeto. So para diagnostico.
thread_local unsigned         t_player = 0;     // Core::serial
std::mutex                    g_decoderMutex;
std::map<uintptr_t, unsigned> g_decoderOwner;   // objeto do VLC -> player
std::set<unsigned>            g_gpuPlayers;

void noteDecoder(const libvlc_log_t* context, bool usingGpu) {
    const char *name = nullptr, *header = nullptr;
    uintptr_t object = 0;
    libvlc_log_get_object(context, &name, &header, &object);
    std::lock_guard lock(g_decoderMutex);
    if (!usingGpu && t_player) g_decoderOwner[object] = t_player;
    const auto owner = g_decoderOwner.find(object);
    if (owner == g_decoderOwner.end()) return;
    if (usingGpu) g_gpuPlayers.insert(owner->second);
    else          g_gpuPlayers.erase(owner->second);
}

void forgetDecoders(unsigned player) {
    std::lock_guard lock(g_decoderMutex);
    std::erase_if(g_decoderOwner, [&](const auto& entry) { return entry.second == player; });
    g_gpuPlayers.erase(player);
}

bool usesGpu(unsigned player) {
    std::lock_guard lock(g_decoderMutex);
    return g_gpuPlayers.count(player) != 0;
}

// Chamado por threads do libVLC para cada linha de log dele: tem de ser barato.
// O VLC anota "resolving <servidor>" e negocia o TLS na mesma thread.
void onVlcLog(void*, int, const libvlc_log_t* context, const char* format, va_list args) {
    thread_local VlcPlayer::TlsRefusal current;
    if (std::strncmp(format, "resolving %s", 12) == 0) {
        const char* host = va_arg(args, const char*);
        current.host = host ? host : "";
        if (current.origin.empty()) current.origin = current.host;
        return;
    }
    if (std::strncmp(format, "looking for %s module", 21) == 0) {   // decodificador novo ou reiniciado
        const char* what = va_arg(args, const char*);
        if (what && std::strcmp(what, "video decoder") == 0) noteDecoder(context, false);
        return;
    }
    if (std::strncmp(format, "Using %s for hardware decoding", 30) == 0) { noteDecoder(context, true); return; }
    if (std::strncmp(format, "TLS handshake error", 19) != 0) return;
    char line[256];
    std::vsnprintf(line, sizeof line, format, args);
    if (!std::strstr(line, "fatal alert") || current.host.empty()) return;   // rede, e nao recusa
    std::lock_guard lock(g_refusalMutex);
    g_refusals.push_back(current);
    if (g_refusals.size() > kMaxRefusals) g_refusals.pop_front();
    ++g_refusalCount;
}

// Uma unica instancia libVLC para todos os players, criada pelo primeiro worker
// que precisar dela (~0,5 s) e mantida ate o fim do processo: recria-la a cada
// "fechou o ultimo, abriu outro" custaria esse meio segundo de novo. O estado
// fica no heap de proposito, para sobreviver a destruicao de estaticos.
libvlc_instance_t* sharedInstance() {
    static std::mutex& mutex = *new std::mutex;
    static libvlc_instance_t* instance = nullptr;
    std::lock_guard<std::mutex> lock(mutex);
    if (!instance) {
        const char* args[] = {
            "--intf=dummy", "--no-video-title-show", "--no-osd", "--no-snapshot-preview",
            "--no-stats", "--no-sub-autodetect-file", "--quiet",
        };
        instance = libvlc_new((int)(sizeof(args) / sizeof(args[0])), args);
        if (instance) libvlc_log_set(instance, onVlcLog, nullptr);
        if (instance) LOG_I("libVLC " + VlcPlayer::versionString() + " initialised");
    }
    return instance;
}

// Roda em threads do libVLC: so mexe no snapshot, nunca chama o libVLC de volta.
void onVlcEvent(const libvlc_event_t* event, void* userData) {
    auto* core = static_cast<VlcPlayer::Core*>(userData);
    t_player = core->serial;
    bool poke = false;
    {
        std::lock_guard<std::mutex> lock(core->stateMutex);
        if (core->ignoreEvents) return;
        State& state = core->state;
        switch (event->type) {
            case libvlc_MediaPlayerOpening:  state = State::Opening; break;
            case libvlc_MediaPlayerBuffering:
                // O libVLC manda Buffering o tempo todo enquanto toca e nao repete
                // Playing depois; cache cheio significa que a imagem voltou a andar.
                if (event->u.media_player_buffering.new_cache >= 100.0f) {
                    if (state == State::Buffering) state = State::Playing;
                } else if (state != State::Paused) {
                    state = State::Buffering;
                }
                break;
            case libvlc_MediaPlayerPlaying:          state = State::Playing; poke = true; break;
            case libvlc_MediaPlayerPaused:           state = State::Paused;  break;
            case libvlc_MediaPlayerStopped:          state = State::Stopped; break;
            case libvlc_MediaPlayerEndReached:       state = State::Ended;   break;
            case libvlc_MediaPlayerEncounteredError: state = State::Error;   break;
            // Faixa nova: o worker precisa silencia-la (ou liga-la) ja.
            case libvlc_MediaPlayerESAdded:
            case libvlc_MediaPlayerESSelected:       poke = true; break;
            default: break;
        }
    }
    if (poke) core->poke();
}

} // namespace

// --- worker -------------------------------------------------------------------

bool VlcPlayer::Core::init() {
    libvlc_instance_t* instance = sharedInstance();
    mp = instance ? libvlc_media_player_new(instance) : nullptr;
    if (!mp) {
        initFailed = true;
        std::lock_guard<std::mutex> lock(mutex);
        lastError = i18n::msg("player.vlc_init_failed");
        LOG_E("nao foi possivel iniciar o libVLC (plugins ausentes?)");
        return false;
    }
    libvlc_media_player_set_hwnd(mp, hwnd);
    // DirectSound tem mudo e volume por player; no mmdevice eles sao do processo
    // inteiro. Com isso trocar de canal nao mexe na faixa e o som sai na hora
    // (religar a faixa levava ~1,5 s para encher o buffer de novo).
    libvlc_audio_output_set(mp, "directsound");
    libvlc_video_set_mouse_input(mp, 0);
    libvlc_video_set_key_input(mp, 0);
    if (libvlc_event_manager_t* events = libvlc_media_player_event_manager(mp)) {
        const libvlc_event_e wanted[] = {
            libvlc_MediaPlayerOpening,    libvlc_MediaPlayerBuffering,  libvlc_MediaPlayerPlaying,
            libvlc_MediaPlayerPaused,     libvlc_MediaPlayerStopped,    libvlc_MediaPlayerEndReached,
            libvlc_MediaPlayerEncounteredError, libvlc_MediaPlayerESAdded, libvlc_MediaPlayerESSelected,
        };
        for (libvlc_event_e e : wanted) libvlc_event_attach(events, e, onVlcEvent, this);
    }
    return true;
}

void VlcPlayer::Core::execStop() {
    if (mp) libvlc_media_player_stop(mp);   // bloqueia ate o decoder encerrar
    active = false;
    savedVideo = -1;
    lastGpu = loggedGpu = -1;
    forgetDecoders(serial);
}

void VlcPlayer::Core::execPlay(const std::string& playUrl, const Options& opts) {
    execStop();
    title = opts.title;

    auto fail = [&](const std::string& why) {
        LOG_E(why);
        { std::lock_guard<std::mutex> lock(mutex); lastError = i18n::msg("player.open_failed"); }
        std::lock_guard<std::mutex> lock(stateMutex);
        state = State::Error;
    };
    if (!mp) {
        std::lock_guard<std::mutex> lock(stateMutex);
        state = State::Error;
        return;
    }

    libvlc_media_t* media = libvlc_media_new_location(sharedInstance(), playUrl.c_str());
    if (!media) { fail("cannot open " + playUrl); return; }

    auto add = [&](const std::string& option) { libvlc_media_add_option(media, option.c_str()); };
    if (!opts.httpReferrer.empty()) add(":http-referrer=" + opts.httpReferrer);
    if (!opts.userAgent.empty())    add(":http-user-agent=" + opts.userAgent);
    add(":http-reconnect");
    if (opts.avoidFalseStart) add(kNoFalseStart);
    // Cache curto deixa o ao vivo perto da borda.
    const int cacheMs = opts.networkCacheMs > 0 ? opts.networkCacheMs : (opts.lowLatency ? 1200 : 4000);
    add(":network-caching=" + std::to_string(cacheMs));
    add(":adaptive-livedelay=2000");
    if (opts.lowLatency) add(":clock-jitter=0");
    add(":no-spu");   // sem desenho de legendas no pacote, o VLC tentaria a cada quadro
    add(opts.hwDecode ? ":avcodec-hw=any" : ":avcodec-hw=none");
    if (opts.decodeThreads > 0) add(":avcodec-threads=" + std::to_string(opts.decodeThreads));
    // A melhor variante dentro dos tetos, desde o inicio. A logica padrao do VLC
    // comeca pela pior e levou ~12 s para subir de 184p a 1080p no teste. O teto de
    // bitrate vale tambem para playlists sem RESOLUTION, em que o de altura nao pega; se
    // nenhuma variante couber, o "fixedrate" fica com a menor.
    if (opts.maxKbps > 0) {
        add(":adaptive-logic=fixedrate");
        add(":adaptive-bw=" + std::to_string(opts.maxKbps * 1000 / 8192));   // em KiB/s
    } else {
        add(":adaptive-logic=highest");
    }
    if (opts.maxHeight > 0) add(":adaptive-maxheight=" + std::to_string(opts.maxHeight));
    libvlc_media_player_set_media(mp, media);
    libvlc_media_release(media);

    {
        std::lock_guard<std::mutex> lock(mutex);
        if (quit || cmd != Cmd::None) return;   // ja ha um pedido mais novo
        std::lock_guard<std::mutex> stateLock(stateMutex);
        state = State::Opening;
        ignoreEvents = false;
    }
    active = true;
    if (libvlc_media_player_play(mp) != 0) { active = false; fail("libvlc_media_player_play failed"); return; }
    LOG_I("libVLC playing " + playUrl);
}

// Liga ou desliga a faixa de video, sempre a partir do que o libVLC diz agora: em
// HLS/TS o id da faixa muda no meio do stream e um id guardado deixa de valer.
void VlcPlayer::Core::applyVideoTrack(bool video) {
    const int current = libvlc_video_get_track(mp);
    if (!video) {
        if (current >= 0) { savedVideo = current; libvlc_video_set_track(mp, -1); }
        return;
    }
    if (current >= 0) return;
    libvlc_track_description_t* tracks = libvlc_video_get_track_description(mp);
    int first = -1, chosen = -1;
    for (libvlc_track_description_t* t = tracks; t; t = t->p_next) {
        if (t->i_id < 0) continue;
        if (first < 0) first = t->i_id;
        if (t->i_id == savedVideo) chosen = savedVideo;
    }
    libvlc_track_description_list_release(tracks);
    if (chosen < 0) chosen = first;
    if (chosen >= 0) libvlc_video_set_track(mp, chosen);
    savedVideo = -1;
}

void VlcPlayer::Core::refresh(bool audible, int wantedVolume, bool videoWanted) {
    // O libVLC descarta o volume definido antes de existir saida de audio, entao
    // confere sempre. O mesmo vale para o mudo.
    int out = libvlc_audio_get_volume(mp);
    if (out >= 0 && out != wantedVolume) {
        libvlc_audio_set_volume(mp, wantedVolume);
        out = wantedVolume;
    }
    if (libvlc_audio_get_mute(mp) != (audible ? 0 : 1)) libvlc_audio_set_mute(mp, audible ? 0 : 1);
    const bool nowPlaying = libvlc_media_player_is_playing(mp) != 0;
    const int  aTracks    = libvlc_audio_get_track_count(mp);
    const bool aOff       = libvlc_audio_get_mute(mp) != 0;   // -1: ainda sem saida de audio
    const bool vout       = libvlc_media_player_has_vout(mp) > 0;
    const bool videoTrack = libvlc_video_get_track_count(mp) > 0;
    // libvlc_video_get_size() devolve a primeira faixa, mas o HLS cria uma faixa
    // nova a cada troca de variante: a atual e a ultima.
    unsigned h = 0;
    if (libvlc_media_t* media = vout ? libvlc_media_player_get_media(mp) : nullptr) {
        libvlc_media_track_t** tracks = nullptr;
        const unsigned n = libvlc_media_tracks_get(media, &tracks);
        for (unsigned i = 0; i < n; ++i)
            if (tracks[i]->i_type == libvlc_track_video && tracks[i]->video->i_height > 0)
                h = tracks[i]->video->i_height;
        if (n > 0) libvlc_media_tracks_release(tracks, n);
        libvlc_media_release(media);
    }

    const bool onGpu = vout && usesGpu(serial);
    // O VLC abre na CPU e passa para a placa logo depois: so vale o que se repetiu.
    const bool steady = lastGpu == (int)onGpu;
    lastGpu = vout ? onGpu : -1;
    if (vout && h > 0 && steady && loggedGpu != (int)onGpu) {
        loggedGpu = onGpu;
        LOG_I("VlcPlayer: " + title + ": video " + std::to_string(h) + "p decodificado na " + (onGpu ? "GPU" : "CPU"));
    }

    std::lock_guard<std::mutex> lock(stateMutex);
    if (ignoreEvents) return;   // a UI ja pediu outra midia
    gpu = onGpu;
    playing = nowPlaying; audioTracks = std::max(0, aTracks); audioOff = aOff;
    outputVolume = out;
    // Ter faixa de video nao basta para comecar: sem saida aberta a janela fica
    // preta. Depois da primeira imagem, porem, a saida pode sumir por instantes
    // (troca de comercial), e ai a janela deve ficar. Com o video desligado de
    // proposito (aba escondida) vale o que ja se sabia.
    if (videoWanted) hasVideo = vout || (hasVideo && videoTrack);
    if (h > 0) videoHeight = (int)h;

}

void VlcPlayer::Core::run() {
    init();
    for (;;) {
        Cmd c; std::string playUrl; Options opts; int pauseReq; int vol;
        bool audio, video, leaving;
        std::deque<std::string> lines;
        {
            std::unique_lock<std::mutex> lock(mutex);
            const auto ready = [&] { return wake || quit || cmd != Cmd::None; };
            if (active) cv.wait_for(lock, std::chrono::milliseconds(250), ready);
            else        cv.wait(lock, ready);
            wake = false;
            c = cmd; cmd = Cmd::None;
            executing = c != Cmd::None;   // sob o lock: busy() nunca ve uma brecha
            if (c == Cmd::Play) { playUrl = url; opts = options; }
            pauseReq = pause; pause = -1;
            vol = volume; audio = wantAudio; video = wantVideo;
            leaving = quit;
            lines.swap(logs);
        }
        for (const auto& line : lines) LOG_I(line);
        if (leaving) break;

        if (c == Cmd::Play) {
            if (mp) {   // antes de tocar, para nenhum canal soar ao abrir
                libvlc_audio_set_mute(mp, audio ? 0 : 1);
                libvlc_audio_set_volume(mp, vol);
            }
            execPlay(playUrl, opts);
        }
        else if (c == Cmd::Stop) execStop();
        executing = false;

        if (active) {
            if (pauseReq >= 0) libvlc_media_player_set_pause(mp, pauseReq);
            applyVideoTrack(video);
            refresh(audio, vol, video);
        }
    }
    execStop();
    if (mp) { libvlc_media_player_release(mp); mp = nullptr; }
    done = true;
}

// --- fachada (thread de UI) ----------------------------------------------------

unsigned VlcPlayer::tlsRefusalCount() { return g_refusalCount.load(); }

std::vector<VlcPlayer::TlsRefusal> VlcPlayer::tlsRefusalsSince(unsigned count) {
    std::lock_guard lock(g_refusalMutex);
    const size_t fresh = std::min<size_t>(g_refusalCount.load() - count, g_refusals.size());
    return {g_refusals.end() - (std::ptrdiff_t)fresh, g_refusals.end()};
}

std::string VlcPlayer::versionString() {
    const char* version = libvlc_get_version();
    return version ? version : "unknown";
}

VlcPlayer::~VlcPlayer() {
    if (m_core && !closed()) {
        beginClose();
        waitClosed({this}, 1800);
    }
    m_surface.destroy();
}

bool VlcPlayer::attach(void* parentHwnd) {
    if (m_core) return true;
    if (!m_surface.create(parentHwnd)) return false;
    m_core = std::make_shared<Core>();
    m_core->hwnd = m_surface.handle();
    // Solta de proposito: o Core pertence tambem a ela, entao um stop preso na
    // rede nunca segura o fechamento do app alem do prazo de waitClosed().
    std::thread([core = m_core] { core->run(); }).detach();
    return true;
}

void VlcPlayer::play(const std::string& url, const Options& opts) {
    if (!m_core) return;
    {
        std::lock_guard<std::mutex> lock(m_core->mutex);
        m_core->cmd     = Core::Cmd::Play;   // substitui um play/stop ainda nao executado
        m_core->url     = url;
        m_core->options = opts;
        m_core->volume  = std::clamp(opts.volume, 0, 200);
        m_core->pause   = -1;
        std::lock_guard<std::mutex> stateLock(m_core->stateMutex);
        m_core->ignoreEvents = true;
        m_core->state        = State::Opening;
        m_core->resetSnapshotLocked();
    }
    m_core->cv.notify_one();
}

void VlcPlayer::stop() {
    if (!m_core) return;
    {
        std::lock_guard<std::mutex> lock(m_core->mutex);
        m_core->cmd = Core::Cmd::Stop;
        std::lock_guard<std::mutex> stateLock(m_core->stateMutex);
        m_core->ignoreEvents = true;
        m_core->state        = State::Idle;
        m_core->resetSnapshotLocked();
    }
    m_core->cv.notify_one();
}

void VlcPlayer::setPaused(bool paused) {
    if (!m_core) return;
    { std::lock_guard<std::mutex> lock(m_core->mutex); m_core->pause = paused ? 1 : 0; }
    m_core->poke();
}

namespace {
// Guarda o valor e acorda o worker so se mudou (chamado a cada quadro).
template <class T>
void setWanted(VlcPlayer::Core* core, T VlcPlayer::Core::*field, T value) {
    if (!core) return;
    {
        std::lock_guard<std::mutex> lock(core->mutex);
        if (core->*field == value) return;
        core->*field = value;
        core->wake = true;
    }
    core->cv.notify_one();
}
} // namespace

void VlcPlayer::setVolume(int volume) {
    setWanted(m_core.get(), &Core::volume, std::clamp(volume, 0, 200));
}
void VlcPlayer::setAudioEnabled(bool enabled)  { setWanted(m_core.get(), &Core::wantAudio, enabled); }
void VlcPlayer::setVideoEnabled(bool enabled)  { setWanted(m_core.get(), &Core::wantVideo, enabled); }

void VlcPlayer::log(const std::string& line) {
    if (!m_core) return;
    { std::lock_guard<std::mutex> lock(m_core->mutex); m_core->logs.push_back(line); }
    m_core->poke();
}

void VlcPlayer::beginClose() {
    m_surface.setVisible(false);
    if (!m_core) return;
    {
        std::lock_guard<std::mutex> lock(m_core->mutex);
        m_core->quit = true;
        std::lock_guard<std::mutex> stateLock(m_core->stateMutex);
        m_core->ignoreEvents = true;
        m_core->state = State::Idle;
        m_core->resetSnapshotLocked();
    }
    m_core->cv.notify_one();
}

bool VlcPlayer::closed() const { return !m_core || m_core->done.load(); }

bool VlcPlayer::waitClosed(const std::vector<VlcPlayer*>& players, int timeoutMs) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    for (;;) {
        if (std::all_of(players.begin(), players.end(), [](VlcPlayer* p) { return p->closed(); })) return true;
        if (std::chrono::steady_clock::now() >= deadline) return false;
        // A janela do vout e filha da nossa: ao ser destruida, o VLC manda mensagem
        // sincrona para esta thread. Dormir sem atende-la seria deadlock.
        MsgWaitForMultipleObjectsEx(0, nullptr, 10, QS_SENDMESSAGE, MWMO_INPUTAVAILABLE);
        MSG msg;
        PeekMessageW(&msg, nullptr, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
    }
}

namespace {
template <class T>
T peek(const VlcPlayer::Core* core, T VlcPlayer::Core::*field, T fallback) {
    if (!core) return fallback;
    std::lock_guard<std::mutex> lock(core->stateMutex);
    return core->*field;
}
} // namespace

State VlcPlayer::state() const           { return peek(m_core.get(), &Core::state, State::Idle); }
bool  VlcPlayer::playing() const         { return peek(m_core.get(), &Core::playing, false); }
bool  VlcPlayer::hasVideo() const        { return peek(m_core.get(), &Core::hasVideo, false); }
int   VlcPlayer::audioTrackCount() const { return peek(m_core.get(), &Core::audioTracks, 0); }
bool  VlcPlayer::audioDisabled() const   { return peek(m_core.get(), &Core::audioOff, true); }
int   VlcPlayer::outputVolume() const    { return peek(m_core.get(), &Core::outputVolume, -1); }
bool  VlcPlayer::gpuDecoding() const     { return peek(m_core.get(), &Core::gpu, false); }
int   VlcPlayer::videoHeight() const     { return peek(m_core.get(), &Core::videoHeight, 0); }
bool  VlcPlayer::initFailed() const      { return m_core && m_core->initFailed.load(); }

bool VlcPlayer::busy() const {
    if (!m_core) return false;
    std::lock_guard<std::mutex> lock(m_core->mutex);
    return m_core->cmd != Core::Cmd::None || m_core->executing.load();
}

int VlcPlayer::volume() const {
    if (!m_core) return 0;
    std::lock_guard<std::mutex> lock(m_core->mutex);
    return m_core->volume;
}

std::string VlcPlayer::lastError() const {
    if (!m_core) return {};
    std::lock_guard<std::mutex> lock(m_core->mutex);
    return m_core->lastError;
}

} // namespace dfiptv::player
