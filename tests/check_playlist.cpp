// Ferramenta: checa uma playlist real. Uso: check_playlist <arquivo|url> <saida.tsv>
#include <windows.h>
#include <psapi.h>

#include "checker/ChannelChecker.h"
#include "parser/M3uParser.h"

#include <chrono>
#include <fstream>
#include <iostream>
#include <thread>

int main(int argc, char** argv) {
    using namespace dfiptv;
    if (argc < 3) return 2;
    auto r = parser::loadPlaylist(argv[1], "real");
    if (!r.ok) { std::cerr << r.error << "\n"; return 1; }
    auto mem = [] { PROCESS_MEMORY_COUNTERS m{}; GetProcessMemoryInfo(GetCurrentProcess(), &m, sizeof m); return m; };
    std::cout << "canais " << r.channels.size() << " memoria antes " << mem().WorkingSetSize / 1048576 << " MB\n";
    checker::ChannelChecker c;
    const auto t0 = std::chrono::steady_clock::now();
    auto secs = [&] { return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - t0).count(); };
    c.start(r.channels);
    for (int i = 0; !c.progress().finished; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        if (i % 40 == 0) { auto p = c.progress(); std::cout << secs() << "s " << p.done << "/" << p.total << std::endl; }
    }
    auto p = c.progress();
    std::cout << "FIM " << secs() << "s total " << p.total << " online " << p.online << " offline " << p.offline
              << " unknown " << p.unknown << " abort='" << p.abortReason << "' pico " << mem().PeakWorkingSetSize / 1048576 << " MB" << std::endl;
    auto res = c.results();
    std::ofstream f(argv[2], std::ios::binary);
    const char* names[] = {"unknown", "online", "offline"};
    for (auto& ch : r.channels) {
        auto it = res.find(ch.id);
        if (it != res.end()) f << names[(int)it->second.health] << '\t' << it->second.reason << '\t' << ch.url << '\t' << ch.userAgent << '\t' << ch.referrer << '\n';
    }
    f.close();
    std::_Exit(0);
}
