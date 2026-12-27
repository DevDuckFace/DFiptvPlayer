// Programa de teste do SubtitlePack; quem usa é run_pack_tests.py.
//   pack_harness <pasta do app> <itens.txt> <travado_s> <escala> <ação>...
// Itens: uma linha por item, "id|arquivo|url|sha256|tamanho|zip|extraído|keep".
// Ações: start, cancel, wait (até parar), ms=<n>, until=<bytes>. No fim imprime o estado.
#include "core/Util.h"
#include "SubtitlePack.h"

#include <windows.h>

#include <cstdio>
#include <fstream>

using namespace dfiptv;
using namespace dfiptv::setup;

static void print(const char* what, const Status& s) {
    static const char* states[] = {"NotInstalled", "Paused", "Downloading", "Waiting", "Verifying", "Installing", "Ready"};
    static const char* errors[] = {"None", "NoConnection", "Interrupted", "Certificate", "Server", "WrongContent",
                                   "NoSpace", "Disk", "Corrupt", "Extract", "Busy"};
    std::printf("%s %s %s %d %llu %llu %llu\n", what, states[static_cast<int>(s.state)], errors[static_cast<int>(s.error)], s.httpStatus,
                (unsigned long long)s.doneBytes, (unsigned long long)s.totalBytes, (unsigned long long)s.needBytes);
    std::fflush(stdout);
}

int wmain(int argc, wchar_t** argv) {
    if (argc == 2 && std::wstring(argv[1]) == L"--items") {   // a lista real, para conferência
        for (const auto& i : subtitles::packItems()) std::printf("%s|%s|%s|%s|%llu|%d\n", i.id.c_str(), i.file.c_str(), i.url.c_str(), i.sha256.c_str(), (unsigned long long)i.size, i.zip);
        return 0;
    }
    if (argc < 5) return 2;
    std::vector<PackItem> items;
    std::ifstream in(argv[2]);
    for (std::string line; std::getline(in, line);) {
        const auto f = util::split(line, '|');
        if (f.size() >= 7) items.push_back({f[0], f[1], f[2], f[3], std::stoull(f[4]), f[5] == "1", std::stoull(f[6]), f.size() > 7 ? f[7] : ""});
    }
    PackOptions o;
    o.allowHttp = true;
    o.stallSeconds = _wtof(argv[3]);
    o.retryScale = _wtof(argv[4]);
    SubtitlePack pack(argv[1], items, o);
    print("inicio", pack.status());
    Status last = pack.status();
    auto poll = [&] {
        const Status s = pack.status();
        if (s.state != last.state || s.error != last.error) print("muda", s);
        last = s;
        Sleep(5);
        return s;
    };
    for (int i = 5; i < argc; ++i) {
        const std::wstring a = argv[i];
        if (a == L"start") pack.start();
        else if (a == L"cancel") pack.cancel();
        else if (a == L"wait") while (poll().busy()) {}
        else if (a.rfind(L"ms=", 0) == 0) Sleep(_wtoi(a.c_str() + 3));
        else if (a.rfind(L"until=", 0) == 0) { const auto n = _wtoi64(a.c_str() + 6); while (poll().busy() && last.doneBytes < static_cast<std::uint64_t>(n)) {} }
    }
    print("fim", pack.status());
    return 0;
}
