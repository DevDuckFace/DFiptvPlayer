#pragma once
#include <imgui.h>

#include <string>
#include <unordered_map>
#include <vector>
#include <mutex>
#include <atomic>
#include <cstdint>

namespace dfiptv::ui {

// Downloads remote images (stream and category thumbnails), decodes them with
// the Windows Imaging Component and uploads them as OpenGL textures.
//
// get() never blocks: it returns nullptr while a fetch is in flight and the
// texture on a later frame. Uploads happen on the render thread inside
// processCompleted(), which the frame loop calls once per frame.
class TextureCache {
public:
    static TextureCache& get();
    ~TextureCache();

    // Returns a texture id for `url`, or nullptr if it is not ready yet.
    // Kicks off a background fetch the first time a url is seen.
    ImTextureID texture(const std::string& url, int* outWidth = nullptr,
                        int* outHeight = nullptr);

    // Live stream previews. Twitch serves them from a fixed URL whose picture
    // changes every few minutes, so a plain cache would keep the first one
    // forever. This fetches a fresh copy once per refreshLive() and keeps
    // returning the previous picture until the new one has arrived, so cards
    // never blink empty.
    ImTextureID liveTexture(const std::string& url, int* outWidth = nullptr,
                            int* outHeight = nullptr);

    // Marks every live preview stale; the next liveTexture() call for each
    // one downloads it again. Cheap: nothing is fetched until a card draws.
    void refreshLive();

    // Loads a local image file. Reads and uploads synchronously on first call,
    // then serves the cached texture; intended for small bundled assets.
    ImTextureID textureFromFile(const std::string& path, int* outWidth = nullptr,
                                int* outHeight = nullptr);

    // Same as textureFromFile(), but reads and decodes on a worker thread; returns
    // 0 until the picture is ready. Used for the channel thumbnails.
    ImTextureID textureFromFileAsync(const std::string& path, int* outWidth = nullptr,
                                     int* outHeight = nullptr);

    // Forgets one image, so the next request loads it again (thumbnail refreshed).
    void invalidate(const std::string& key);

    // Uploads whatever finished decoding since the last frame. Render thread only.
    void processCompleted();

    // Drops every texture; used when the user signs out.
    void clear();

    size_t pendingCount() const;

private:
    struct Entry {
        unsigned int textureId = 0;
        int          width     = 0;
        int          height    = 0;
        bool         failed    = false;
        int          lastUsed  = 0;      // ImGui frame, for eviction
    };
    struct Decoded {
        std::string          url;
        std::vector<uint8_t> pixels;   // RGBA8
        int                  width  = 0;
        int                  height = 0;
        bool                 failed = false;
    };

    TextureCache() = default;

    void fetch(const std::string& url);
    ImTextureID lookup(Entry& entry, int* outWidth, int* outHeight);
    void evictOld();

    mutable std::mutex               m_mutex;
    std::unordered_map<std::string, Entry> m_entries;
    std::unordered_map<std::string, bool>  m_inFlight;
    std::vector<Decoded>             m_completed;
    std::atomic<int>                 m_activeFetches{0};
    std::atomic<int>                 m_activeFiles{0};
    // Bumped by refreshLive(); part of the cache key (and of the fetch URL,
    // which the CDN ignores) so each refresh downloads the picture again. The
    // CDN itself keeps previews for up to 5 minutes, Twitch's own cadence.
    std::atomic<uint64_t>            m_liveEpoch{0};
    // Preview base URL -> cache key of the newest copy that finished loading.
    std::unordered_map<std::string, std::string> m_liveLatest;

    // Twitch card art is small; a hard ceiling keeps VRAM bounded on long sessions.
    static constexpr size_t kMaxEntries   = 900;
    static constexpr int    kMaxConcurrent = 8;
    static constexpr int    kMaxFileLoads  = 4;
};

// Decodes an encoded image (JPEG/PNG/etc.) into RGBA8 using WIC.
// Returns false if the bytes are not a supported image.
bool decodeImage(const std::vector<uint8_t>& encoded, std::vector<uint8_t>& rgbaOut,
                 int& width, int& height);

} // namespace dfiptv::ui
