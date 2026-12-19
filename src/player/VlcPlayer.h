#pragma once
#include "player/VideoSurface.h"

#include <string>
#include <vector>
#include <mutex>
#include <atomic>

struct libvlc_instance_t;
struct libvlc_media_player_t;
struct libvlc_media_t;

namespace dfiptv::player {

// In-process video playback through libVLC, rendered into a child window that
// sits over the OpenGL surface. Nothing is spawned as a separate process, so
// the picture is genuinely part of the application window.
class VlcPlayer {
public:
    enum class State { Idle, Opening, Buffering, Playing, Paused, Stopped, Ended, Error };

    struct Options {
        std::string title;
        // Empty by default: nothing is sent unless the channel asks for it
        // (#EXTVLCOPT). No provider-specific referrer is hard-coded.
        std::string httpReferrer;
        std::string userAgent;
        bool        lowLatency   = true;
        int         volume       = 80;
        int         networkCacheMs = 0;   // 0 => derived from `lowLatency`
        // When playing a master playlist, caps the rendition VLC may select.
        // 0 leaves the choice to VLC (or means the URL is already a variant).
        int         maxHeight    = 0;
        // Saida de audio por player (ex.: "directsound"); vazio => padrao (mmdevice).
        std::string audioOutput;
    };

    VlcPlayer() = default;
    ~VlcPlayer();

    VlcPlayer(const VlcPlayer&)            = delete;
    VlcPlayer& operator=(const VlcPlayer&) = delete;

    // Creates the libVLC instance and the video surface. Safe to call twice.
    bool attach(void* parentHwnd);
    void detach();

    bool available() const { return m_instance != nullptr; }

    // Plays a URL (HLS playlist, direct media) or a local file path.
    bool play(const std::string& url, const Options& opts);
    void stop();
    void setPaused(bool paused);
    void togglePause();

    bool  playing() const;
    // True once the stream has a video track. Audio-only streams (radio) stay
    // false, so the UI can show the channel's name and logo instead.
    bool  hasVideo() const;
    // Number of audio tracks libVLC has for the stream (0 until it is known).
    int   audioTrackCount() const;
    State state() const { return m_state.load(); }

    // --- transport ----------------------------------------------------------
    void   setVolume(int volume);          // 0..200
    int    volume() const { return m_volume.load(); }
    // Volume que o libVLC reporta para este player (diagnostico; -1 sem saida de audio).
    int    outputVolume() const;
    // libVLC drops a volume set while the stream has no audio output yet
    // (right after play, or on every restart), and the stream then comes up
    // at full volume. Call each frame: it re-applies volume() whenever the
    // output disagrees. Cheap; does nothing until audio exists.
    void   syncAudio();
    void   seekRelative(double seconds);
    void   setPosition(float fraction);    // 0..1
    float  position() const;               // 0..1, -1 when unknown
    int64_t timeMs() const;                // -1 when unknown
    int64_t lengthMs() const;              // 0 for live streams
    bool   seekable() const;

    // Stops (false) or resumes (true) video decoding while the stream, audio
    // and timing keep running. Used for live tabs that are out of sight: they
    // stay connected without paying for a 1080p decode nobody sees. Resuming
    // shows the picture again at the next keyframe. Non-blocking; a no-op
    // until the stream has a video track.
    void   setVideoEnabled(bool enabled);
    bool   videoEnabled() const { return m_savedVideoTrack.load() < 0; }
    // Same for audio. This, not volume, is how a player is silenced: on
    // Windows libVLC's volume belongs to the whole process's audio session,
    // so setting one player to 0 silenced (or un-silenced) all of them.
    void   setAudioEnabled(bool enabled);
    bool   audioEnabled() const { return m_savedAudioTrack.load() < 0; }
    // Mudo por libVLC (libvlc_audio_set_mute): a faixa continua tocando, so sem som.
    // Usado pelo MultiPlayer; nao desativa a faixa de audio.
    void   setMute(bool muted);
    bool   isMuted() const;
    // Faixa de audio desativada agora (libvlc_audio_get_track == -1). Leitura direta do libVLC.
    bool   audioDisabled() const;

    // --- surface ------------------------------------------------------------
    void setBounds(int x, int y, int width, int height) { m_surface.setBounds(x, y, width, height); }
    void setVisible(bool visible)                       { m_surface.setVisible(visible); }
    // Lets UI drawn over the video (menus, overlays) show through.
    void setClipExclusion(int x, int y, int width, int height,
                          int x2 = 0, int y2 = 0, int width2 = 0, int height2 = 0) {
        m_surface.setClipExclusion(x, y, width, height, x2, y2, width2, height2);
    }

    // HWND da janela de video desta celula (nullptr antes de attach()).
    void* surfaceHandle() const { return m_surface.handle(); }

    const std::string& lastError()  const { return m_lastError; }
    const std::string& currentUrl() const { return m_currentUrl; }

    // Human-readable libVLC version, for the About screen.
    static std::string versionString();

private:
    void releaseMedia();
    void hookEvents();

    libvlc_instance_t*     m_instance = nullptr;
    libvlc_media_player_t* m_player   = nullptr;
    libvlc_media_t*        m_media    = nullptr;

    VideoSurface        m_surface;
    std::atomic<State>  m_state{State::Idle};
    // Video track deselected by setVideoEnabled(false); -1 while video is on.
    std::atomic<int>    m_savedVideoTrack{-1};
    std::atomic<int>    m_savedAudioTrack{-1};
    std::string         m_lastError;
    std::string         m_currentUrl;
    std::atomic<int>    m_volume{80};   // written by the playback worker too
};

} // namespace dfiptv::player
