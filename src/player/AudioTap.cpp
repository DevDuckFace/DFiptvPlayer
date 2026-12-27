#include "player/AudioTap.h"
#include "core/Log.h"
#include "core/Util.h"
#include "player/AudioTapPlugin.h"

#include <vlc/vlc.h>
#include <windows.h>

#include <atomic>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <iterator>
#include <mutex>

namespace dfiptv::player {

namespace {
constexpr int64_t kMaxQueueUs = 10'000'000;
constexpr int64_t kMaxGapUs   = 40'000;   // o pts oscila uns poucos ms sem haver corte

int64_t lengthUs(const AudioBlock& b) { return 1'000'000LL * (int64_t)b.mono.size() / b.rate; }
}

struct AudioTap::State {
    TapAttachFn attach = nullptr;
    TapListenFn listen = nullptr;

    std::atomic<unsigned>   source{0};
    std::mutex              mutex;      // so para copias curtas: a thread de som passa por aqui
    std::condition_variable changed;
    std::deque<AudioBlock>  queue;
    int64_t                 queuedUs = 0;
    unsigned                lastSource = 0;
    const void*             player = nullptr;
    unsigned                stream = 0;
    int                     rate = 0;
    int64_t                 nextPts = 0;
    bool                    restart = true;
};

AudioTap& AudioTap::instance() {
    static AudioTap& tap = *new AudioTap;
    return tap;
}

AudioTap::AudioTap() : m(*new State) {
    const std::wstring path = util::widen(util::exeDir()) + L"\\plugins\\audio_filter\\libdfiptv_tap_plugin.dll";
    const HMODULE dll = LoadLibraryW(path.c_str());
    const DWORD error = GetLastError();
    if (dll) {
        m.attach = reinterpret_cast<TapAttachFn>(GetProcAddress(dll, "dfiptv_tap_attach"));
        m.listen = reinterpret_cast<TapListenFn>(GetProcAddress(dll, "dfiptv_tap_listen"));
    }
    if (!available()) LOG_W("AudioTap: plugin ausente (Windows " + std::to_string(error) + "); sem audio para a legenda");
}

bool     AudioTap::available() const    { return m.attach && m.listen; }
unsigned AudioTap::source() const       { return m.source; }
int64_t  AudioTap::now()                { return libvlc_clock(); }
void     AudioTap::attach(void* player) { if (available()) m.attach(player); }

void AudioTap::changeSource(bool any) {
    if (!available()) return;
    m.listen(nullptr, nullptr);
    std::deque<AudioBlock> old;   // liberado fora do lock
    {
        const std::lock_guard lock(m.mutex);
        m.player   = nullptr;
        m.source   = any ? ++m.lastSource : 0;
        m.restart  = true;
        m.queuedUs = 0;
        old.swap(m.queue);
    }
    m.changed.notify_all();
}

void AudioTap::listen(const void* player) {
    if (!available()) return;
    {
        const std::lock_guard lock(m.mutex);
        if (player == m.player) return;
        m.player  = player;
        m.restart = true;
    }
    m.listen(player, [](const void* from, unsigned stream, const float* samples, unsigned frames,
                        unsigned channels, unsigned rate, int64_t pts) {
        if (!frames || !channels || !rate) return;
        AudioBlock block;
        block.mono.resize(frames);
        for (float& out : block.mono) {
            float sum = 0;
            for (unsigned c = 0; c < channels; ++c) sum += *samples++;
            out = sum / (float)channels;
        }
        block.rate = (int)rate;
        block.pts  = pts;

        State& s = instance().m;
        {
            const std::lock_guard lock(s.mutex);
            if (from != s.player) return;   // o canal acabou de mudar
            block.source  = s.source;
            block.restart = s.restart || stream != s.stream || block.rate != s.rate || std::llabs(pts - s.nextPts) > kMaxGapUs;
            s.restart   = false;
            s.stream    = stream;
            s.rate      = block.rate;
            s.nextPts   = pts + lengthUs(block);
            s.queuedUs += lengthUs(block);
            s.queue.push_back(std::move(block));
            while (s.queuedUs > kMaxQueueUs && s.queue.size() > 1) {   // ninguem esta lendo
                s.queuedUs -= lengthUs(s.queue.front());
                s.queue.pop_front();
                s.queue.front().restart = true;
            }
        }
        s.changed.notify_one();
    });
}

bool AudioTap::read(std::vector<AudioBlock>& out, std::chrono::milliseconds wait) {
    std::deque<AudioBlock> got;
    {
        std::unique_lock lock(m.mutex);
        const unsigned source = m.source;
        // Desligar acorda quem espera; quem chama ja desligado espera, para nao girar a toa.
        m.changed.wait_for(lock, wait, [&] { return !m.queue.empty() || (source && !m.source); });
        got.swap(m.queue);
        m.queuedUs = 0;
    }
    out.insert(out.end(), std::make_move_iterator(got.begin()), std::make_move_iterator(got.end()));
    return !got.empty();
}

} // namespace dfiptv::player
