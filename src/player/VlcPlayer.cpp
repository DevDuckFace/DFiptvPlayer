#include "player/VlcPlayer.h"
#include "core/Util.h"
#include "core/Log.h"

#include <vlc/vlc.h>

#include <algorithm>

namespace dfiptv::player {

namespace {

// Maps libVLC's event ids onto our coarse state enum.
void onVlcEvent(const libvlc_event_t* event, void* userData) {
    auto* state = static_cast<std::atomic<VlcPlayer::State>*>(userData);
    switch (event->type) {
        case libvlc_MediaPlayerOpening:      state->store(VlcPlayer::State::Opening);   break;
        case libvlc_MediaPlayerBuffering: {
            // libVLC keeps sending buffering events while it plays, mostly at
            // 100%, and never repeats the Playing event afterwards. Storing
            // them verbatim left a healthy stream reading "Buffering" forever,
            // which the watchdog then took for a stall and reconnected.
            // A full cache means the picture is moving again.
            const float cache = event->u.media_player_buffering.new_cache;
            const VlcPlayer::State prev = state->load();
            if (cache >= 100.0f) {
                if (prev == VlcPlayer::State::Buffering) state->store(VlcPlayer::State::Playing);
            } else if (prev != VlcPlayer::State::Paused) {
                state->store(VlcPlayer::State::Buffering);
            }
            break;
        }
        case libvlc_MediaPlayerPlaying:      state->store(VlcPlayer::State::Playing);   break;
        case libvlc_MediaPlayerPaused:       state->store(VlcPlayer::State::Paused);    break;
        case libvlc_MediaPlayerStopped:      state->store(VlcPlayer::State::Stopped);   break;
        case libvlc_MediaPlayerEndReached:   state->store(VlcPlayer::State::Ended);     break;
        case libvlc_MediaPlayerEncounteredError: state->store(VlcPlayer::State::Error); break;
        default: break;
    }
}

} // namespace

VlcPlayer::~VlcPlayer() { detach(); }

std::string VlcPlayer::versionString() {
    const char* version = libvlc_get_version();
    return version ? version : "unknown";
}

namespace {

// One libVLC instance shared by every player. Creating an instance loads the
// plugin cache, the codec modules and their threads (~0.5 s and tens of MB),
// which is wasted work for each extra tab when several streams are open;
// media players are cheap and independent on top of a shared instance.
std::mutex         g_instanceMutex;
libvlc_instance_t* g_instance     = nullptr;
int                g_instanceRefs = 0;

libvlc_instance_t* acquireInstance() {
    std::lock_guard<std::mutex> lock(g_instanceMutex);
    if (!g_instance) {
        // Plugins are found by default in <dir of libvlc.dll>\plugins, which is
        // where the build stages them (with plugins.dat). VLC 3.0.21 no longer
        // accepts --plugin-path, so it is not passed.
        std::vector<const char*> args = {
            "--intf=dummy",
            "--no-video-title-show",
            "--no-osd",
            "--no-snapshot-preview",
            "--no-stats",
            "--no-sub-autodetect-file",
            "--quiet",
            "--no-xlib",
        };
        g_instance = libvlc_new((int)args.size(), args.data());
        if (!g_instance) return nullptr;
        LOG_I("libVLC " + VlcPlayer::versionString() + " initialised");
    }
    ++g_instanceRefs;
    return g_instance;
}

void releaseInstance() {
    std::lock_guard<std::mutex> lock(g_instanceMutex);
    if (g_instanceRefs <= 0 || --g_instanceRefs > 0) return;
    libvlc_release(g_instance);
    g_instance = nullptr;
}

} // namespace

bool VlcPlayer::attach(void* parentHwnd) {
    if (!m_surface.create(parentHwnd)) return false;
    if (m_instance) return true;

    m_instance = acquireInstance();
    if (!m_instance) {
        m_lastError = "libvlc_new failed (plugins missing?)";
        LOG_E(m_lastError);
        return false;
    }

    m_player = libvlc_media_player_new(m_instance);
    if (!m_player) {
        m_lastError = "libvlc_media_player_new failed";
        LOG_E(m_lastError);
        releaseInstance();
        m_instance = nullptr;
        return false;
    }

    // Render into our child window rather than a window of VLC's own.
    libvlc_media_player_set_hwnd(m_player, m_surface.handle());
    libvlc_video_set_mouse_input(m_player, 0);
    libvlc_video_set_key_input(m_player, 0);
    libvlc_audio_set_volume(m_player, m_volume.load());

    hookEvents();
    return true;
}

void VlcPlayer::hookEvents() {
    libvlc_event_manager_t* events = libvlc_media_player_event_manager(m_player);
    if (!events) return;
    const libvlc_event_e wanted[] = {
        libvlc_MediaPlayerOpening,   libvlc_MediaPlayerBuffering,
        libvlc_MediaPlayerPlaying,   libvlc_MediaPlayerPaused,
        libvlc_MediaPlayerStopped,   libvlc_MediaPlayerEndReached,
        libvlc_MediaPlayerEncounteredError,
    };
    for (libvlc_event_e e : wanted)
        libvlc_event_attach(events, e, onVlcEvent, &m_state);
}

void VlcPlayer::detach() {
    stop();
    if (m_player) {
        libvlc_media_player_release(m_player);
        m_player = nullptr;
    }
    if (m_instance) {
        releaseInstance();
        m_instance = nullptr;
    }
    m_surface.destroy();
}

void VlcPlayer::releaseMedia() {
    if (m_media) {
        libvlc_media_release(m_media);
        m_media = nullptr;
    }
}

bool VlcPlayer::play(const std::string& url, const Options& opts) {
    if (!m_instance || !m_player) {
        m_lastError = "libVLC is not initialised";
        return false;
    }

    libvlc_media_player_stop(m_player);
    releaseMedia();
    m_savedVideoTrack = -1;   // a new stream starts with its video on
    m_savedAudioTrack = -1;   // ...and its audio

    m_media = libvlc_media_new_location(m_instance, url.c_str());
    if (!m_media) {
        m_lastError = "cannot open " + url;
        LOG_E(m_lastError);
        m_state = State::Error;
        return false;
    }

    // Headers only when the channel supplies them (#EXTVLCOPT).
    if (!opts.httpReferrer.empty())
        libvlc_media_add_option(m_media, (":http-referrer=" + opts.httpReferrer).c_str());
    if (!opts.userAgent.empty())
        libvlc_media_add_option(m_media, (":http-user-agent=" + opts.userAgent).c_str());
    libvlc_media_add_option(m_media, ":http-reconnect");

    // A short network cache keeps live playback near the broadcast edge; VODs
    // benefit from a larger one because seeking refills it.
    int cacheMs = opts.networkCacheMs > 0 ? opts.networkCacheMs
                                          : (opts.lowLatency ? 1200 : 4000);
    libvlc_media_add_option(m_media, (":network-caching=" + std::to_string(cacheMs)).c_str());
    libvlc_media_add_option(m_media, ":adaptive-livedelay=2000");
    if (opts.lowLatency) libvlc_media_add_option(m_media, ":clock-jitter=0");
    if (!opts.audioOutput.empty())
        libvlc_media_add_option(m_media, (":aout=" + opts.audioOutput).c_str());

    // Playing the master playlist lets VLC's adaptive demuxer own the stream,
    // which is what survives Twitch swapping playlists at the end of an advert.
    // The quality the user picked becomes a ceiling instead of a fixed URL.
    if (opts.maxHeight > 0) {
        libvlc_media_add_option(m_media,
                                (":adaptive-maxheight=" + std::to_string(opts.maxHeight)).c_str());
        libvlc_media_add_option(m_media, ":adaptive-logic=highest");
    }

    libvlc_media_player_set_media(m_player, m_media);
    libvlc_media_player_set_hwnd(m_player, m_surface.handle());

    m_volume = std::clamp(opts.volume, 0, 200);
    libvlc_audio_set_volume(m_player, m_volume.load());

    if (libvlc_media_player_play(m_player) != 0) {
        m_lastError = "libvlc_media_player_play failed";
        LOG_E(m_lastError);
        m_state = State::Error;
        return false;
    }

    m_currentUrl = url;
    m_lastError.clear();
    m_state = State::Opening;
    // Visibility is driven by the UI thread each frame. Calling ShowWindow from
    // the playback worker would cross into the window's owning thread and can
    // deadlock if that thread is busy.
    LOG_I("libVLC playing " + url);
    return true;
}

void VlcPlayer::stop() {
    // Blocking: libVLC waits for the decoder to unwind. Callers must run this
    // off the UI thread (see PlaybackQueue).
    if (m_player) libvlc_media_player_stop(m_player);
    releaseMedia();
    m_savedVideoTrack = -1;
    m_savedAudioTrack = -1;
    m_currentUrl.clear();
    m_state = State::Idle;
}

int VlcPlayer::audioTrackCount() const {
    return m_player ? libvlc_audio_get_track_count(m_player) : 0;
}

bool VlcPlayer::hasVideo() const {
    return m_player && libvlc_video_get_track_count(m_player) > 0;
}

bool VlcPlayer::playing() const {
    if (!m_player) return false;
    return libvlc_media_player_is_playing(m_player) != 0;
}

void VlcPlayer::setPaused(bool paused) {
    if (m_player) libvlc_media_player_set_pause(m_player, paused ? 1 : 0);
}

void VlcPlayer::togglePause() {
    if (m_player) libvlc_media_player_pause(m_player);
}

int VlcPlayer::outputVolume() const {
    return m_player ? libvlc_audio_get_volume(m_player) : -1;
}

void VlcPlayer::setVolume(int volume) {
    m_volume = std::clamp(volume, 0, 200);
    if (m_player) libvlc_audio_set_volume(m_player, m_volume.load());
}

void VlcPlayer::seekRelative(double seconds) {
    if (!m_player || !seekable()) return;
    libvlc_time_t now = libvlc_media_player_get_time(m_player);
    if (now < 0) return;
    libvlc_time_t target = now + (libvlc_time_t)(seconds * 1000.0);
    libvlc_media_player_set_time(m_player, std::max<libvlc_time_t>(0, target));
}

void VlcPlayer::setPosition(float fraction) {
    if (!m_player || !seekable()) return;
    libvlc_media_player_set_position(m_player, std::clamp(fraction, 0.0f, 1.0f));
}

float VlcPlayer::position() const {
    if (!m_player) return -1.0f;
    return libvlc_media_player_get_position(m_player);
}

int64_t VlcPlayer::timeMs() const {
    if (!m_player) return -1;
    return (int64_t)libvlc_media_player_get_time(m_player);
}

int64_t VlcPlayer::lengthMs() const {
    if (!m_player) return 0;
    libvlc_time_t length = libvlc_media_player_get_length(m_player);
    return length > 0 ? (int64_t)length : 0;
}

void VlcPlayer::syncAudio() {
    if (!m_player) return;
    const int current = libvlc_audio_get_volume(m_player);   // -1: no output yet
    const int wanted  = m_volume.load();
    if (current >= 0 && current != wanted) libvlc_audio_set_volume(m_player, wanted);
}

void VlcPlayer::setAudioEnabled(bool enabled) {
    if (!m_player) return;
    if (!enabled) {
        if (m_savedAudioTrack.load() >= 0) return;          // already off
        const int track = libvlc_audio_get_track(m_player);
        if (track < 0) return;                              // no audio yet
        m_savedAudioTrack = track;
        libvlc_audio_set_track(m_player, -1);
    } else {
        const int track = m_savedAudioTrack.exchange(-1);
        if (track >= 0) libvlc_audio_set_track(m_player, track);
        // HLS/TS: o id salvo pode nao existir mais. Se a faixa continua desativada,
        // usa a primeira faixa de audio valida da lista do libVLC.
        if (libvlc_audio_get_track(m_player) == -1) {
            libvlc_track_description_t* desc = libvlc_audio_get_track_description(m_player);
            for (libvlc_track_description_t* d = desc; d; d = d->p_next) {
                if (d->i_id >= 0) { libvlc_audio_set_track(m_player, d->i_id); break; }
            }
            libvlc_track_description_list_release(desc);
        }
    }
}

void VlcPlayer::setVideoEnabled(bool enabled) {
    if (!m_player) return;
    if (!enabled) {
        if (m_savedVideoTrack.load() >= 0) return;          // already off
        const int track = libvlc_video_get_track(m_player);
        if (track < 0) return;                              // no video yet
        m_savedVideoTrack = track;
        libvlc_video_set_track(m_player, -1);
    } else {
        const int track = m_savedVideoTrack.exchange(-1);
        if (track >= 0) libvlc_video_set_track(m_player, track);
    }
}

void VlcPlayer::setMute(bool muted) {
    if (m_player) libvlc_audio_set_mute(m_player, muted ? 1 : 0);
}

bool VlcPlayer::audioDisabled() const {
    return m_player && libvlc_audio_get_track(m_player) == -1;
}

bool VlcPlayer::isMuted() const {
    return m_player && libvlc_audio_get_mute(m_player) == 1;
}

bool VlcPlayer::seekable() const {
    return m_player && libvlc_media_player_is_seekable(m_player) != 0;
}

} // namespace dfiptv::player
