# DFiptvPlayer — Architecture

IPTV player for Windows, derived from DFTwitchStream. Same technical base: C++20, Win32,
GLFW + OpenGL 3.3, Dear ImGui (docking, v1.91.9b), libVLC 3.0.24 embedded in-process,
nlohmann/json. Current version: 1.10.0.

This document is the contract between the layers. Each layer has a clear boundary:
code outside it only uses the public interface described here.

---

## 1. Overview

```
  +-----------------------------------------------------------------------+
  |  app/  App (window, loop)                                             |   <- owns the lifecycle
  +-----------------------------------+-----------------------------------+
                                      |
  +-----------------------------------v-----------------------------------+
  |  ui/  MainView + panels                                               |   <- user interface
  +------+---------------+-----------------+--------------------+---------+
         |               |                 |                    |
  +------v-----+  +------v-----+  +--------v-------+  +---------v---------+
  | storage/   |  | parser/    |  | player/        |  | subtitles/        |
  | JSON in    |  | M3U/M3U8   |  | MultiPlayer -> |  | SubtitleService   |
  | appDataDir |  | -> Channel |  | VlcPlayer (xN) |  | -> helper process |
  +------+-----+  +------+-----+  +--------+-------+  +---------+---------+
         |               |                 |                    |
         +---------------+------------+----+--------------------+
                                      |
    models/  (Channel, Playlist)                                              <- no dependencies
    core/    (Log, Util, Http, I18n)                                          <- utilities
```

Dependency rules (do not break them):

- `models/` includes nothing from the project.
- `parser/`, `storage/`, `player/` and `subtitles/` do **not** include `ui/` or `app/`.
- `subtitles/` does not include `player/` either: it receives the sound through `AudioInput`, which `ui/` connects to the player.
- `ui/` may use everything above; only `ui/` and `app/` call ImGui.
- `core/` knows nothing about the domain layers.
- Nothing may depend on Twitch (the Twitch code was removed).

---

## 2. Folder structure

| Folder | Contents | Status |
|---|---|---|
| `src/main.cpp` | Entry point (DPI, mutex, `App::init/run/shutdown`) | ready |
| `src/app/` | `App` (GLFW window, ImGui, title bar, `post`/`runAsync` queue), `WindowChrome` (no native title bar) | ready |
| `src/core/` | `Log` (log in `dfiptv.log`), `Util` (strings, paths, `appDataDir()`), `Http` (WinHTTP), `I18n` + `lang/*.inc` (texts in nine languages), `VlcLoader` (loads libVLC) | ready |
| `src/models/` | `Channel`, `Playlist` | **defined** |
| `src/parser/` | `M3uParser` — M3U/M3U8 → `Channel` | ready |
| `src/storage/` | `PlaylistStore`, `FavoritesStore` — JSON in `%LOCALAPPDATA%\DFiptvPlayer` | ready |
| `src/player/` | `VlcPlayer`, `VideoSurface`, `PlaybackQueue` (reused from the original) + `MultiPlayer`, `ThumbnailService`, `AudioTap` (sound for the subtitles), `VlcWaitFix` | ready |
| `src/subtitles/` | `SubtitleService` (automatic subtitles), logic for sentences, language and timing, `PackItems.h` (what the installer downloads); `helper/` is the separate program `dfiptv-legenda.exe`, with the headers of NeMo-Speech.cpp | ready |
| `src/checker/` | `ChannelChecker` — tests the channels of a playlist ("Check playlist") | ready |
| `src/ui/` | `Theme`, `Fonts`, `TextureCache` (base); `MainView`, `PlaylistPanel`, `ChannelBrowser`, `FavoritesView`, `SubtitleView`, `SubtitleLook`, `CaptionCanvas`, `SubtitleCapture`, `SubtitleModels` | ready |
| `assets/` | title bar icon (`duck.png`) and `app.ico` | inherited |
| `res/` | `app.rc`, manifest, executable icon; `legenda.rc` and `legenda.manifest` (version information and UTF-8 of `dfiptv-legenda.exe`) | ready |
| `installer/` | Installer and uninstaller: wizard in four languages (`setup.cpp`), packing tool (`pack.cpp`), download of VLC (`VlcRuntime`, `VlcPackage`) and of the automatic subtitles (`SubtitlePack`) | ready |
| `vlc/` | `plugins.txt` (allowlist of libVLC plugins) and `VlcVersion.h.in` (template for the pinned version) | ready |
| `licenses/` | License texts of the parts used by the automatic subtitles; they ship inside the installer | ready |
| `tests/` | Tests of the parser, storage, checker, languages and subtitles; `installer/`, `player/` and `subtitles/` have their own (see [section 9](#9-build-tests-and-installer)) | ready |

Data folders (runtime, outside the repository):

- `%LOCALAPPDATA%\DFiptvPlayer\playlists.json` — playlist metadata
- `%LOCALAPPDATA%\DFiptvPlayer\favorites.json` — ids of the favorite channels
- `%LOCALAPPDATA%\DFiptvPlayer\dfiptv.log` — log

---

## 3. Models (`src/models/`)

```cpp
namespace dfiptv::models {
enum class ChannelType { Tv, Radio };

struct Channel {
    std::string id;          // hash(playlistId + url), stable; key for favorites
    std::string name;        // text after the #EXTINF comma (or tvg-name)
    std::string url;         // HLS, DASH, HTTP(S), RTSP, RTP, UDP, RTMP, file
    std::string logo;        // tvg-logo
    std::string group;       // group-title ("" => "No category")
    std::string tvgId;
    ChannelType type;        // parser::guessType
    std::string playlistId;
};

struct Playlist {
    std::string id, name, source;  // source: local path or URL
    bool isUrl;
    int64_t addedAt;               // unix seconds
    std::vector<Channel> channels; // in memory only; not written to playlists.json
};
}
```

The formats and protocols VLC must play (`.m3u`, `.m3u8`, `.ts`, `.mp4`, `.mkv`,
`.mpg/.mpeg`, `.avi`, `.mpd`, `.mp3`, `.aac`; HLS, MPEG-DASH, HTTP/HTTPS, RTSP, RTP,
UDP, RTMP) are the responsibility of `VlcPlayer`; the model only stores the `url`.
If the URL is itself an `.m3u/.m3u8` playlist inside a channel, the player and parser layers handle it.

---

## 4. Parser (`src/parser/M3uParser.h`)

| Function | Responsibility |
|---|---|
| `ParseResult parseM3u(const std::string& content, const std::string& playlistId)` | Parses M3U/M3U8 text: `#EXTM3U`, `#EXTINF` with `tvg-id`, `tvg-name`, `tvg-logo`, `group-title`; `#EXTGRP` as a fallback for the group; a URL without `#EXTINF` becomes a channel whose name is the URL. Accepts BOM and CRLF. |
| `ParseResult loadPlaylist(const std::string& source, const std::string& playlistId)` | Reads a local file or downloads a URL (through `core/Http`) and calls `parseM3u`. Does not block the UI: the UI calls it inside `App::runAsync` and returns the result through `App::post`. |
| `models::ChannelType guessType(const models::Channel&)` | Heuristic: "radio"/"rádio" in the group or name, or an `.aac`/`.mp3` URL => Radio; otherwise Tv. |

`ParseResult { bool ok; std::string error; std::vector<models::Channel> channels; }`

---

## 5. Storage (`src/storage/Storage.h`)

| Class / function | Responsibility |
|---|---|
| `std::string dataDir()` | `util::appDataDir()` (creates the folder if missing). |
| `PlaylistStore` | `load()` / `save()` of `playlists.json`; `all()`, `add(Playlist)` (returns the id), `remove(id)`, `find(id)`. |
| `FavoritesStore` | `load()` / `save()` of `favorites.json`; `isFavorite(channelId)`, `toggle(channelId)`, `ids()`. |

Rules: JSON with `nlohmann/json`; atomic writes (write `*.tmp`, then rename);
missing file = empty state, no error; corrupted JSON = log + `*.bad` backup
+ empty state. The channels of each playlist are **not** saved: they are
parsed again from `source` when the app opens.

---

## 6. Player (`src/player/`)

One `VlcPlayer` per open channel, each drawing into a child window
(`VideoSurface`) inside the main window, in Grid or Tabs.

**Main rule: no `libvlc_*` call on the UI thread.** A stop or an open can take
seconds on a server that does not answer.

- Each `VlcPlayer` has its own thread. The UI only records what it wants (the latest
  request wins) and reads an in-memory snapshot, updated by events and every 250 ms.
- Only window operations stay on the UI thread. The window is destroyed after the
  stream has stopped; whoever waits for that must pump messages (`VlcPlayer::waitClosed`),
  otherwise it hangs, because VLC's window is a child of ours.

### MultiPlayer (`MultiPlayer.h`)

| Method | Responsibility |
|---|---|
| `open(channel)` | Queues the channel and selects it. At most 3 open at the same time (non-HLS channels, spaced out), and one per frame. |
| `close(id)` / `closeAll()` | Disappears from the list at once; stops in the background. |
| `reload(id)` | Starts over: forgets failures and the network quality cap. |
| `select(id)` | Only the selected channel has sound; the others keep playing muted, without pausing. |
| `setVolume`, `setMuted` | One volume and one mute for the whole app. They apply to whichever channel is selected and persist when channels are switched, opened or reconnected. Each player has its own output (DirectSound), and muted players also receive the volume, so switching never causes a louder instant. |
| `place(x, y, w, h)`, `setCellGap`, `setLayout`, `setVisible` | Area, gap between the videos, Grid/Tabs and window visibility. |
| `tick()` | Every frame. Queue, reconnection, quality, windows. Only reads memory. |
| `status()` | One `Status` per channel: `state`, `hasVideo`, `queued`, `offline`, `error`, cell etc. |
| `setGridQuality`, `setDecoder` | User options; open channels reopen gradually, two at a time, the one being heard first. The next one waits for the picture to return (up to 8 s). |
| `gpuReleased` | After `setDecoder(Cpu)`: no channel decodes on the graphics card any more, including those still closing. With 16 channels it takes about 30 s. |
| `setAudioTap(on)`, `audioTap()` | Delivers the decoded audio of the selected channel (automatic subtitles). See [`AudioTap`](#audio-for-the-subtitles-audiotap). |
| `activeStreams()` | Pass it to `ThumbnailService::setPlaybackLoad()`. |

- **Reconnection:** waits of 2, 4, 8 and 16 s; at the 5th failure in a row the channel stays
  `offline` until `reload()` or a new `open()`.
- **Quality:** the best one for a channel on its own or selected in Tabs (full screen uses Tabs).
  Side by side, the cap comes from `setGridQuality` and does not depend on how many channels there are:

  | Level | Height | Bitrate |
  |---|---|---|
  | `Low` (default) | up to 360p | 1000 kbps |
  | `Medium` | up to 480p | 1500 kbps |
  | `High` | up to 720p | 3000 kbps |

  It uses `adaptive-logic=fixedrate` with `adaptive-bw` (in KiB/s) and `adaptive-maxheight`: the bitrate
  also applies without `RESOLUTION` in the playlist, and if no variant fits, VLC takes the smallest one.
  `highest`, used before, picked the largest one without `RESOLUTION`. Changing the cap reconnects the channel; the
  one that was on its own reopens once, 8 s after the second one is opened. A channel with a single quality does not
  change, and the player learns not to reopen it for this reason.
- **Graphics card or processor** (`setDecoder`): with `Gpu`, a channel whose format the card refuses uses the CPU
  on its own. In the grid, with the graphics card, each decoder has one thread; if the card refuses and the
  picture is larger than 480p, the channel reopens once with automatic threads. `Status::gpu` and the log say which one is in use.
  With subtitles on, `MainView` forces `Cpu`, to leave the card to the speech model. With TinyASR, which does not use the card for speech,
  the choice in Settings stays (`TinyStatus::active`). If TinyASR fails, the default model takes over and the videos go to the processor; the
  helper waits up to 30 s for the card to have room before sharing the model with the RAM.
- **Slow internet:** accumulated stalls (5 s, minus 0.1 s per good second)
  lower that channel's cap: 1080, 720, 480, 360. After 5 min without problems it
  tries one step up; if it stalls again within 3 min, the next wait doubles (max. 40 min).
- In Tabs, the hidden tab has its video turned off; the UI draws the "no
  video" frame only for the selected cell.

### ThumbnailService (`ThumbnailService.h`)

`request`, `state`, `path` and `version` only touch memory and can be called per
card and per frame. A request goes through:

1. **Probe** (up to 32 at a time): downloads the playlist and one segment through WinHTTP. 404,
   refusal and DNS errors fail at once and are left out for 10 min. A timeout gets a second
   chance, with a 10 s limit, in a slow queue with 4 slots.
2. **Capture** (automatic, by number of cores, fewer while channels are playing):
   libVLC decodes the bytes from memory and the first frame becomes a 256x144 JPG.

- An image up to 24 h old appears at once; one older than 30 min is refreshed in the background.
  `version(id)` changes when the image is replaced (the file path does not change).
- **Do not use VLC's network here.** Its HTTP/2, on top of gnutls, sometimes reads invalid
  memory and crashes the process (0xC0000005 in `libgnutls_plugin.dll`): 8 crashes in 60
  runs with 30 thumbnails. When downloading through WinHTTP, the plugin is not even loaded. Exceptions
  that still open through VLC: DASH, RTSP and the like, byte-range and SAMPLE-AES.
- **Tell VLC which demux to use** (`demuxFor`). When opening something that is not HLS, it tests whether
  it is DASH, through `libxml`; two simultaneous opens free the same global memory
  twice and corrupt the heap. That is why an unknown format is captured one at a time, and
  `MultiPlayer` spaces out the opening of non-HLS channels (one at a time, at most 2 s each).

### VLC crash over HTTPS (worked around)

- **Symptom:** 0xC0000005 in `libgnutls_plugin.dll` with a channel playing.
- **Cause** (3.0.21 and 3.0.24): TLS False Start. On a **TLS 1.2 server with HTTP/2**, VLC's sending
  thread starts before the handshake is finished; the receiving thread completes it through
  `gnutls_handshake`, which clears the buffer being sent.
- **Workaround:** the media option `VlcPlayer::kNoFalseStart` removes ECDHE/DHE, without which there is no
  False Start. It also applies to segments and keys, even on another server. With 12 channels
  on a local server: 5 crashes in 5 runs without it, 0 in 5 with it.
- **Effect on security:** it only removes ciphers (from 29 to 10); TLS 1.3 and certificate
  verification stay the same. On TLS 1.2, forward secrecy is lost.
- **Who refuses:** a TLS 1.2 server that only accepts ECDHE. VLC records the refusal and the
  server name (`VlcPlayer::tlsRefusalsSince`), and only the channel that depends on it is reopened:
  `MultiPlayer` reopens it at once with the default negotiation (~1.7 s in total), without counting it as a failure,
  and remembers the server until the app closes. If these servers use HTTP/2, they **still carry the old risk**.
- **Reach** (200 servers from iptv-org, December 25, 2026; 187 answered): 81% are TLS 1.3, with no risk;
  5% are TLS 1.2 with HTTP/2, and half of those accept the workaround. 7% refuse it and open on the 2nd attempt.
- Queuing or spacing out the opens does not help: the race is inside a single connection.
- **New VLC version:** run `tests/player/tls12_server.js` without the workaround; if 12 channels no longer
  crash VLC, the option can be removed.

`PlaybackQueue` is not used by anything (left over from DFTwitchStream).

### VLC thread waits (`VlcWaitFix`)

- **Symptom:** high and very variable CPU use with several channels, even with the graphics card decoding.
  With 16 channels, more than 100 thousand context switches per second.
- **Cause** (3.0.21 and 3.0.24): when it loads, `libvlccore.dll` looks for `WaitOnAddress` in
  `kernel32.dll`, but the function is in `kernelbase.dll`. Not finding it, it uses an emulation meant for
  Windows 7: 32 queues for all the threads of the process, and every wake-up wakes the whole queue.
- **Fix:** `useNativeVlcWaits` replaces, in memory, the three internal pointers (wake one,
  wake all, wait) with the Windows functions. The file and its signature do not change. It only acts on the
  official 3.0.24, and only if the layout matches completely; otherwise nothing changes and the log says why.
- **When to call it:** with `libvlccore.dll` just loaded and before any libVLC
  instance. A thread already waiting through the emulation would be stuck.
- **Why making the lookup succeed is not enough:** on that path, VLC's initialization calls a
  pointer that only the emulation fills in, and the DLL does not even load.
- **Measured** (i7-3770, RTX 3060, app with 16 channels, 4 alternating runs): 38% CPU in 1.4.0
  (31 to 51%) and 14% in 1.5.0 (12 to 16%); context switches, from 275 thousand to 10 thousand per second.
- **Turn it off:** `--vlc-original-waits`.
- **New VLC version:** the fix becomes inactive. To find out whether it is still needed, run
  `PlayerSmoke grid` with 16 channels and see whether CPU use is still high and variable.

### Audio for the subtitles (`AudioTap`)

- **What it does:** delivers the decoded sound of the selected channel, before volume and mute, without
  a second connection. `MultiPlayer::setAudioTap(bool)` turns it on and off; the consumer reads with
  `AudioTap::instance().read()`, from its own thread.
- **How:** a plugin of ours (`plugins/audio_filter/libdfiptv_tap_plugin.dll`, source
  `AudioTapPlugin.cpp`, LGPL) joins each player's audio chain and returns the same block
  untouched. Turning it on or off and switching channels only changes which player is copied: nothing reconnects.
- **Attached per player:** libVLC creates an empty `audio-filter` option in each player, which
  hides the one from `libvlc_new`. That is why `AudioTap::attach` fills it in before playback.
- **Source:** `source()` is already the new one when `select()`, `open()` or `close()` returns, and it is never
  repeated; 0 = none. Switching empties the queue. That is why `m_selected` only changes in `setSelected()`.
- **Lead time:** `pts` is the time at which the block will be heard, on the `now()` clock. On live channels it arrives
  about 1.3 s ahead; VLC limits it to 2 s (`AOUT_MAX_PREPARE_TIME`), and a larger cache does not change
  that. Right after opening or stalling, the lead time is almost zero.
- **Slow reader:** the queue holds 10 s and drops the oldest; the sound never waits. The block
  following a loss, a reconnection or a jump comes with `restart`.
- **Restarts on live channels:** they come from the broadcaster delivering data late; the sound cuts out just the same without the plugin.
  On the channel measured (A Haber, HLS), VLC's reserve was 1.1 s, and `network-caching` of 4 and 8 s and
  `adaptive-livedelay` of 10 s did not change it. Without `clock-jitter=0` it grew to 3.2 s, but with
  more cuts at the start (one run). Left as it is (December 27, 2026).
- **Lifetime:** `AudioTap` is never destroyed, and the plugin only compares the player's address, never
  accesses it. Closing a channel or the app with the mode turned on is safe.
- **Without the plugin:** the app plays normally and `available()` returns `false`.
- **VLC 3.x only:** the plugin uses that version's internal API. It is not in `vlc/plugins.txt`, which is the
  list for the VLC package.

### Subtitle engine (`src/subtitles/`)
- **Path:** `SubtitleService` (in the app) reads `AudioTap` and talks through pipes to `dfiptv-legenda.exe`, which loads the speech
  model and starts llama.cpp's own `llama-server.exe` for the translation. App and helper must have the same `kProtocol`. No subtitle text goes to the log.
- **Translation server (`helper/Server.h`):** a separate process, so its version can change without depending on the structures in `llama.h`, and
  so any model works: the request uses the chat format inside the model file. It listens only on 127.0.0.1, on a random port, with a new key each time;
  the helper checks that the port belongs to the process it started. Job objects close it with the helper or the app, even after a crash.
  `--cache-ram 0` is required: by default it would keep up to 8 GB of old requests in RAM. The answer is streamed because that is how
  the server notices a cancellation at once.
- **The person's own models (`ModelFile.h`, `helper/Trial.h`):** there is no list of accepted models. Any `.gguf` that llama.cpp opens can translate, and
  any that it opens and that can hear can be used for speech; llama.cpp decides. Type, language, speed and quality never refuse a model: it only has to open and
  answer without an error, and the person judges the subtitles. Files of the NeMo family (Nemotron, Parakeet, Canary) are recognized by their header and
  run on NeMo-Speech.cpp. A file that disappears or stops opening falls back to the default. The choices are in
  `%LOCALAPPDATA%\DFiptvPlayer\legenda.json`; the files are not copied.
- **Speech engines** share the `Ear` interface (`helper/Speech.h`): `Speech` (NeMo-Speech.cpp, live: Nemotron, the default), `NemoPieces`
  (`helper/NemoPieces.h`, NeMo models that only transcribe finished pieces, such as Parakeet TDT and Canary) and `ChunkSpeech`
  (`helper/ChunkSpeech.h`, speech models for llama.cpp, in a second `llama-server.exe`). The last two share `helper/PieceEar.h`, which cuts the sound.
- **`PieceEar`** sends the current phrase again every 0.64 s or at a short pause. `SpeechCutter.h` decides when to send and where a phrase ends (0.5 s
  pause, or the quietest point after 11 s). In `ChunkSpeech`, the last two words are
  held back, and all but the last six go back to the model as the start of its answer. `NemoPieces` shows only what came out the same twice in a row.
- **Capture sound (`CaptureFilter.h`):** volume (100% to 500%) and "Remove background" (off by default) for the copy of the sound that goes to the speech model;
  the sound of the video does not pass through it. It runs in `Listener::hear`, after the `Resampler`, only on new sound. With nothing on, the samples come out
  identical. The background cut is plain filters, without AI: a 4th-order high-pass at 150 Hz, -6 dB low shelf at 300 Hz, +4 dB peak at 2.5 kHz and +3 dB
  high shelf at 4 kHz. A limiter keeps the peaks at 0.95. It flattens the difference between voice and background, so `SpeechCutter` looks for the pauses in the
  sound before the limiter. The app sends `Msg::Sound` before the first audio and at each change. The choice goes to `legenda.json` (`sound`) 0.7 s after the
  person stops changing it. In short tests with the default model, subtitles did not get better.
- **Companion file:** the mmproj is optional. For a llama.cpp speech model, the app looks for one in the model's folder (with sound, same width, closest
  name) and opens the model with or without it. If the model opens but cannot hear, the state is `NeedsCompanion` and the person selects the mmproj, which is
  not compared with the model. Its path goes to `legenda.json` (`speech.mmproj`). NeMo models do not use one.
- **Tested by us (not a limit):** Nemotron 3.5 ASR Streaming 0.6B and Hy-MT3 1.8B, the defaults, and Qwen3-ASR 1.7B Q8 for speech. Ndizi (Gemma 4 E2B
  with an mmproj) only opened and captioned a short English clip. Parakeet and Canary were not tested:
  `NemoPieces` was only compiled.
- **TinyASR (optional, GPL-3.0-or-later):** a separate program, `dfiptv-tinyasr.exe`, with its source in `tinyasr/`. It runs on the processor, with 2 threads
  (1 with fewer than 4 logical processors), and talks to
  the helper only through anonymous pipes; the protocol is in `tinyasr/README.md`. Neither side includes the other's headers. `TinyPacks.h` has the fixed
  name, size and SHA256 of everything the app may download: the program, from this project's GitHub releases, and the packs, from Hugging Face at a fixed
  revision. Nothing is downloaded without a click. Everything is in `%LOCALAPPDATA%\DFiptvPlayer\tinyasr`: the program in `1\`, the packs in `modelos\`.
- **Newer llama.cpp (`LlamaUpdate.h`):** only when the person clicks. Official repository, SHA256 published by GitHub, test, and only then it is used. It does not use
  `/releases/latest`, which has no Windows zip. The default speech engine always uses the
  package's version, the only one tested with NeMo's module. Speech models for llama.cpp run on the downloaded one too (`RuntimeStatus::speechToo`), so the update is then
  also tested by listening. A model the person chose only has to open and answer in this test; the quality check applies to the default one.
- **File names in any language:** NeMo opens the model by its ANSI name, so `res/legenda.manifest` makes ANSI mean UTF-8 in the helper.
- **Text that does not move:** the new translation continues from what has already been shown. Translating the whole sentence at the end would change
  words already read in 19 of 33 sentences, with no clear gain.
- **Busy graphics card:** `Stats::behind` stays on for 10 s when part of the speech was not captioned. With a model in RAM it is always off.
- **Graphics card memory:** a model that does not fit in the card also uses the PC's RAM instead of being refused; subtitles get slower, sometimes too slow to follow the speech.
  To fit entirely, the models need 806 MB free beyond the size of their files (2.8 GB with the default ones), or 1000 MB with an mmproj. Vulkan does not
  subtract what other programs use, so `helper/GpuMemory.h` reads the Windows counter (adds about 1.4 s to the startup).
  If that fails, Vulkan's number is used. With TinyASR only the translator uses the card, and the margin is 500 MB.
- **When it does not fit (`Place` in `helper/Server.h`):** `llama-server.exe` (translation and chosen speech models) tries three places in order: all on the card; what fits on
  the card and the rest in RAM (`-fit on`, leaving 256 MB for the videos); only processor and RAM (`-ngl 0`). Without room, it starts from the second.
  Nemotron stays on the card, where Vulkan may use RAM (`GGML_VK_ALLOW_SYSMEM_FALLBACK`), or, if it does not open, runs on the processor.
  If memory runs out while in use, the service reopens the helper once with more in RAM. While opening, it tries up to the last place.
- **Slower limits:** with a model in RAM (`Msg::Mode`), the service waits longer before giving up on the helper or on a late translation (20 s). The log says how much
  memory was free and where each model was opened. A model is no longer refused for being slow. None of this was tested with real models (December 29, 2026).
- **Known limit, PC memory:** the two processes use about 1 GB of RAM, but in 1.6.0, with only the helper, about 7.7 GB were committed, which count towards the
  Windows limit (RAM plus page file). On an 8 GB PC with a small or disabled page file, subtitles may not start. Not tested.

### Tests (`tests/player/`)

Sound is checked by its sound: `SoundCheck` (per medium) and `PlayerSmoke sound` (volume, switching,
mute, reconnection, quality, no louder instant) record only the audio of their own process. The state of a track does not prove that sound came out.

`PlayerSmoke` has its own `CMakeLists.txt` and is built outside the project. Modes: `ui`,
`first`, `net`, `sound`, `tap` (audio for the subtitles), `toggle` (switches graphics card/CPU with channels open), `quality`, `load`, `loop`, `crash`, `crashplay`, `thumbs`,
`grid` (cost of the grid), `options` (changes with channels open) and `cycles` (reports a stuck player); usage at the top
of the `.cpp`. Copy the plugins preserving their dates (`cp -a`): with an outdated `plugins.dat`,
libVLC takes several seconds to start.

---

## 7. UI (`src/ui/`)

| File | Status | Responsibility |
|---|---|---|
| `MainView` | ready | Root of the content: Playlists, Player, Favorites and Settings. |
| `PlaylistPanel` | ready | Lists the saved playlists; add from a file or URL; remove; choose the active one; runs the check. |
| `ChannelBrowser` | ready | TV/Radio filter; categories (`group`) on the left; channel list with search; multiple-selection checkbox; favorite star. The **Open** button for the selected channels calls `MultiPlayer::open` for each one. |
| `FavoritesView` | ready | Favorites tab: list from `FavoritesStore`; open and remove from favorites. |
| `SubtitleView` | ready | Draws the subtitles: fixed strip below the videos in the Grid, box over the video in Tabs and full screen. The text comes ready from `SubtitleService`. |
| `CaptionCanvas` | ready | Paints the background and the letters of the subtitle in a bitmap with transparency. In the Grid strip and in the sample it becomes a texture; over the video, a layered window. |
| `SubtitleLook`, `SubtitleStyle` | ready | "Appearance" in Settings: font, bold, size, color and background, with a live sample. |
| `SubtitleCapture` | ready | "Capture sound" in Settings: volume and background cut of the sound the speech model hears. It only draws; `SubtitleService` stores and applies. |
| `SubtitleModels` | ready | "Models" in Settings: choose a translation or speech model and update llama.cpp. It only draws and passes the clicks on; `SubtitleService` checks, tests and stores. |
| `SubtitleFlow` | ready | Logic of the running text in the Grid, Tabs and full screen: two lines that fill up to the end, without moving words already shown. No ImGui. |
| `Theme`, `Fonts`, `TextureCache` | inherited | Colors, fonts, logo thumbnails (texture cache). |

**Control bar** (`MainView::drawControlBar`): a single one, below the videos, in Grid and in Tabs. It is ImGui in the
window itself, with reserved space, and appears whenever a channel is open. Reload, full screen and close
act on the selected channel; volume and mute apply to the whole app. The volume (0 to 100) is stored in `config.json`
(`"volume"`), and changing it unmutes. The tooltips open inside the bar, because above it the video would cover them.

- **Full screen:** the same bar, for 2.5 s after the last mouse movement. The native video window covers what
  ImGui draws, so `cutVideo` cuts off its bottom strip (`SetWindowRgn`) while the bar is showing.
- **Selected channel in the Grid:** 3 px red outline (`col::kRing`), in the gap between the cells
  (`MultiPlayer::setCellGap`). There is no outline in Tabs or in full screen.

**Subtitles over the video:** the native video window covers what ImGui draws, so the subtitle is a child window of the
main one (`CaptionLayer`, `WS_EX_LAYERED`), placed over the video and transparent to the mouse. It no longer cuts a hole in
the video window. The style is stored in `config.json` as `"subtitleStyle"` (`font`, `bold`, `size`, `color`,
`background`); an unknown value falls back to the default.

**Languages** (`src/core/I18n.h`): pt, en, es, fr, de, it, tr, ru and zh, one file per language in
`src/core/lang/`, compiled into the executable. Starts in the Windows language (or English) and can be changed in Settings.
Screen text only through keys. The installer has its own table (`installer/src/texts.inc`), in pt, en, zh and ru.

**Check playlist** (`src/checker/`): tests every channel, including the hidden ones. Those off the air are
hidden (`PlaylistStore::setHidden`), those that came back reappear, and the uncertain ones stay as they were.
If cancelled or stopped by a lack of internet, it hides nothing. "Restore" brings them all back.

`App` exposes `post(fn)` (returns to the UI thread) and `runAsync(fn)` (background
work, e.g. downloading a playlist). Never touch ImGui outside the UI thread.

---

## 8. Layer responsibilities

| Layer | Provides | Files |
|---|---|---|
| **Base** | App window and lifecycle, utilities, models, layers and contracts | `src/main.cpp`, `src/app/*`, `src/core/*`, `src/models/*`, `Theme`, `Fonts` and `TextureCache` in `src/ui/` |
| **Parser and storage** | `parseM3u`, `loadPlaylist`, `guessType`; `PlaylistStore`, `FavoritesStore` | `src/parser/*`, `src/storage/*` |
| **Player** | `MultiPlayer`; `VlcPlayer::Options` without the Twitch referrer; grid of players | `src/player/MultiPlayer.*`, `src/player/Vlc*` |
| **Subtitles** | `SubtitleService`: state, current caption and target language; starts and stops the helper `dfiptv-legenda.exe`, which recognizes and translates the speech | `src/subtitles/*`, including `helper/` |
| **Interface** | `MainView` with tabs, `PlaylistPanel`, `ChannelBrowser`, `FavoritesView`, `SubtitleView`; integration with storage/parser/player/subtitles | `src/ui/*` (except `Theme`, `Fonts`, `TextureCache`); `src/app/App.*` only to connect the panels |

Parser/storage, player and subtitles do not depend on each other; the interface uses them through their public headers.
It also connects `AudioTap` (player) to the `AudioInput` of `SubtitleService`.

---

## 9. Build, tests and installer

A single script does everything:

```powershell
.\build.bat      # configures + builds Release, runs tests, creates dist\
```

Result: `dist\DFiptvPlayer-<version>-setup.exe` (about 2.5 MB).

- `build.bat` finds `vcvars64.bat` by itself (vswhere, then the default paths). It uses Ninja; without Ninja, the Visual Studio generator.
- Dependencies downloaded by CMake (`FetchContent`): GLFW 3.4, nlohmann/json 3.11.3, Dear ImGui v1.91.9b-docking, libVLC 3.0.24 (`.7z`, only for the headers and import lib). The first configuration needs the internet.
- Development post-build step: copies `libvlc.dll`, `libvlccore.dll` and `plugins/` to `build\bin`, so the app runs straight from the build.
- Every run rebuilds everything: `build.bat` deletes `build\` except the sources in `build\_deps\*-src`.
- Tests run by `build.bat`, all at the same time: `tests/test_parser_storage.cpp`, `tests/test_checker.cpp`, `tests/test_i18n.cpp` (same keys in the nine languages, no fixed text on the screens) and `tests/test_subtitles.cpp` (subtitle logic). They are compiled with `cl` by the script itself, which stops without creating the installer unless all four pass.
- `tests/run_tests.bat` runs the same four on their own, without building the app. It needs the dependencies from an earlier build.
- Run by hand: the player tests ([`tests/player/`](#tests-testsplayer)) and the installer ones ([Installer languages and options](#installer-languages-and-options)).
- Version: only in `project(VERSION)` in `CMakeLists.txt`; the app, installer, resources, manifests and setup file name all take it from there.

### Installer (`installer/`)

- `dfiptv-pack` appends the `dist` staging folder to the `dfiptv-setup.exe` stub, compressed with LZMS. The staging folder contains only `DFiptvPlayer.exe`, `dfiptv-legenda.exe`, `plugins\audio_filter\libdfiptv_tap_plugin.dll`, `assets\`, `licenses\`, `README.md` and `LICENSE`. VLC and the subtitle models are not inside: the installer downloads them.
- During installation, `installer/src/VlcRuntime.cpp` downloads `https://download.videolan.org/pub/videolan/vlc/3.0.24/win64/vlc-3.0.24-win64.zip` (WinHTTP, progress, 3 attempts, cancellation), checks the fixed SHA256 `fcf30850…a6323` (the one published by VideoLAN), extracts it with `tar.exe` and copies `libvlc.dll`, `libvlccore.dll`, `vlc-cache-gen.exe` and `plugins\`. Then `vlc-cache-gen` generates `plugins\plugins.dat`, and the shortcuts and the uninstaller are created.
- Updating over an existing version: `vlcRuntimeCurrent` downloads the package again if the installed `libvlc.dll` and `libvlccore.dll` are not exactly the installer's version (3.0.24), whether older or newer, or if a file or an allowlisted plugin is missing. The `vlc-update` folder from 1.4.0 is deleted. The download comes before the app files are replaced.
- User data is in `%LOCALAPPDATA%\DFiptvPlayer`, outside the install folder; installing and updating do not touch it.
- To update libVLC: first read [Pinned libVLC version](#pinned-libvlc-version); then change the four `DFIPTV_VLC_*` values in `CMakeLists.txt` together (version, SHA256 of the 7z and of the zip, size of the zip). The installer receives them through `generated/VlcVersion.h`.
- Silent install: `DFiptvPlayer-<version>-setup.exe /S /D=<folder>`. If it fails, the reason goes to `%LOCALAPPDATA%\DFiptvPlayer-setup-error.txt`. Uninstall: `uninstall.exe /uninstall /S`.
- FFmpeg is not part of the product.

## 10. Conventions

- Namespace: `dfiptv` (layers: `dfiptv::models`, `dfiptv::parser`, `dfiptv::storage`, `dfiptv::player`, `dfiptv::ui`).
- UI texts come from `src/core/lang/*.inc`, in nine languages, always through a key and never written directly in the code (`tests/test_i18n.cpp` checks this). Code identifiers and comments in English or Portuguese, without mixing them in the same file.
- Stubs marked with `// STUB:` at the top of the `.cpp`. Whoever implements one removes the marker.
- Do not add Twitch code.

### libVLC plugins (allowlist)

- `vlc/plugins.txt` is the only list. CMake generates `build\generated\VlcPlugins.h` from it; the installer embeds it, and the development build copies only those plugins to `build\bin\plugins`.
- The 3.0.21 package has 367 plugins (132 MB). The allowlist has 89; on December 24, 2026, with 83, once installed, plugins + `plugins.dat` add up to 36.1 MB.
- Coverage tested with `tests/player/PluginCheck.cpp` (see `tests/player/README.txt`): ts, mkv, avi, mpg, mp4, mp3, aac, HLS, DASH, HTTP/HTTPS MP4 and PNG thumbnails, both in the development build and in the installed app.
- **Audio converters are required** (`speex_resampler`, `*_channel_mixer`). Without them VLC decodes, but 44.1 kHz sound comes out silent on a 48 kHz sound card. PluginCheck does not notice; use `tests/player/SoundCheck.cpp`, which measures the sound produced.
- RTMP: not verified. The package has no dedicated plugin, but avcodec did try to connect in one test and the server did not answer.
- RTSP: the live555 plugin is on the list, but no public RTSP server answered from the test network; it was left unverified.

### Automatic subtitles package (`installer/src/SubtitlePack`)

- **Who downloads it:** the installer, never the app. The list is in `src/subtitles/PackItems.h` (fixed URL, version, size and SHA256), used
  by both; the app only calls `packReady(exe folder)` and `itemDir(exe folder, id)`.
- **Folder:** `<app folder>\legendas\<id>\`; the version is part of the `id`. The download goes to `baixando\<id>.part`; after the
  SHA256 check it is assembled in `<id>.tmp` and only then gets its final name. New version: downloads only what changed and deletes the old one at the end.
- **Zips:** only what is in `keep` is extracted. NeMo's `ggml*.dll` and `llama.dll` are left out: they require AVX2. The llama.cpp ones have
  one variant per processor and serve both.
- **Audio plugin:** `libdfiptv_tap_plugin.dll` (target `dfiptv_tap`) is ours and ships inside the installer, in
  `plugins\audio_filter`. It is not in `vlc/plugins.txt`. It is written after old plugins are cleaned up and before `plugins.dat`.
- **Helper:** `dfiptv-legenda.exe` (target of the same name, `src/subtitles/helper/`) sits next to the app and ships inside the installer.
  The installer closes the one in its own folder when updating and uninstalling. It takes ~0.5 s to give back the graphics card memory; `closeHelper` waits until the files are free. Always `/MT`.
  It does the same with the translation server that the helper starts (`llama-server.exe`), but only in `legendas\<id>\` and in
  `%LOCALAPPDATA%\DFiptvPlayer\llama\<version>\`: chosen by path, because the person may have a llama.cpp of their own.
  And with `dfiptv-tinyasr.exe`, only in `%LOCALAPPDATA%\DFiptvPlayer\tinyasr\<version>\`.
- **TinyASR:** not inside the installer. If `dfiptv-tinyasr-1.zip` is next to it, with the size and SHA256 from `src/subtitles/TinyPacks.h`, the installer
  copies it to `<app>\tinyasr\` (`takeTinyProgram`), and the app uses that copy instead of downloading. Missing or different: it goes on without saying anything.
  `build.bat tinyasr` calls `tinyasr\build.bat` (needs Rust 1.101+: `DFIPTV_CARGO` or `cargo` in the PATH), copies the `.zip` to `dist\` and shows its SHA256 and size.
  A new build has a different SHA256: publish the `.zip` that matches `TinyPacks.h`, or change the values there and build the app again. The normal build does
  not need Rust; it only stops if a `.zip` in `dist\` is not the expected one.
- **Order:** app, VLC and registry first, subtitles last. If the subtitles fail or are cancelled, the app stays installed.
- **Updating:** what is already there is checked by SHA256 and not downloaded again. Unticking the option does not delete it.
- **Dropped connection:** continues from where it stopped, even after the installer is closed. With no progress, it tries 5 more times (2, 5, 10, 20 and
  30 s) and stops with the reason. A watchdog (`Watchdog.h`, also used for the VLC download) shows a message on
  screen after 5 s without a single byte and drops the connection after 30 s: WinHTTP's time limits do not cover everything, and a stalled read ignores
  Cancel.
- **Network:** follows redirects only over https. A size different from the expected one (a network's sign-in page) does not touch what
  has already been downloaded.
- **Uninstalling:** always deletes `legendas`, what was downloaded in the app (`llama` and `tinyasr`, in `%LOCALAPPDATA%\DFiptvPlayer`) and the thumbnails in `%TEMP%\DFiptvPlayer\thumbs`; playlists, favorites and settings only if the person chooses to.

### Installer languages and options

- Texts only in `installer/src/texts.inc`, one column per language. New language: one column, one value in `Lang` and one line in
  `kLangs` (`Texts.h`), and one block in `setup.rc`. Questions use `ask()`: MessageBox shows its buttons in the Windows language.
- Starts in the language from the app's `config.json`, if it is one of the four; otherwise in the Windows one; otherwise in English. On a new install, the
  language chosen by hand (or with `/LANG`) becomes the app's; if there is already a `config.json` or `playlists.json`, nothing changes. The
  uninstaller uses `SetupLanguage`, from the uninstall key.
- `/S` silent, `/D=<folder>`, `/LANG=pt|en|zh|ru`, `/SUBTITLES=yes|no` (silent without it: only checks or continues what is already
  in the folder). Exit code: 0 success, 1 not installed, 3 installed without the subtitles.
- **Tests, without internet:** configure with `-DDFIPTV_SETUP_TEST=ON` in a separate folder (never publish that exe) and run
  `tests/installer/run_setup_tests.py` (`funcional` for the functional tests, or `telas`, which saves an image of each screen). The download on its own:
  `tests/subtitles/build_harness.bat <folder>` and `run_pack_tests.py`.

### Pinned libVLC version

- The app always uses libVLC 3.0.24 from its own folder. It does not look for, download or switch versions (the 1.4.0 updater was removed).
- **Changing the VLC version requires first reviewing the player's performance fix, made for exactly 3.0.24** (see [VLC thread waits](#vlc-thread-waits-vlcwaitfix)). Only then change the four `DFIPTV_VLC_*` values.
- `loadVlc()` (`src/core/VlcLoader`) loads `libvlccore.dll` and then `libvlc.dll` by full path, at the start of `main`. Nothing may call libVLC before that. An old `vlc-update` folder is ignored by the app and deleted by the installer and the uninstaller.
- The exe links `libvlc.dll` with delay-load. The SDK's `libvlc.lib` does not work for that, so CMake generates another one.
