#pragma once
// Linha de comando, lida uma única vez. Só os modos de teste usam:
//   --data-dir <pasta>     dados isolados (não toca nos do usuário)
//   --test-window <LxA>    janela desse tamanho, invisível, sem foco e sem som
//   --ui-scale <1.25>      força a escala da interface
//   --add-playlist, --open-playlist, --test-section, --test-open-n, --test-select,
//   --test-input, --test-fullscreen, --test-check, --test-dialog, --test-overlay, --auto-scroll, --test-log-clicks, --test-perf,
//   --test-log-cuts

#include "core/Log.h"
#include "core/Util.h"

#include <windows.h>
#include <shellapi.h>

#include <string>
#include <vector>

namespace dfiptv::ui {

inline const std::vector<std::wstring>& commandLine() {
    static const std::vector<std::wstring> args = [] {
        std::vector<std::wstring> v;
        int argc = 0;
        if (LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc)) {
            for (int i = 0; i < argc; ++i) v.push_back(argv[i]);
            LocalFree(argv);
        }
        return v;
    }();
    return args;
}

inline bool hasArg(const wchar_t* name) {
    const auto& v = commandLine();
    for (std::size_t i = 1; i < v.size(); ++i)
        if (v[i] == name) return true;
    return false;
}

// Valor que segue o argumento, ou "" se ausente.
inline std::string argValue(const wchar_t* name) {
    const auto& v = commandLine();
    for (std::size_t i = 1; i + 1 < v.size(); ++i)
        if (v[i] == name) return util::narrow(v[i + 1]);
    return {};
}

// --test-perf: escreve no log quanto passou desde o início do processo.
inline void perfMark(const char* what) {
    static const bool on = hasArg(L"--test-perf");
    if (!on) return;
    FILETIME created{}, x{}, now{};
    GetProcessTimes(GetCurrentProcess(), &created, &x, &x, &x);
    GetSystemTimeAsFileTime(&now);
    const auto u64 = [](FILETIME f) { return (static_cast<unsigned long long>(f.dwHighDateTime) << 32) | f.dwLowDateTime; };
    LOG_I(std::string("perf: ") + what + " em " + std::to_string((u64(now) - u64(created)) / 10000) + " ms");
}

} // namespace dfiptv::ui
