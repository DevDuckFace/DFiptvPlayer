#pragma once
// Janela do Windows para escolher um arquivo, usada por Adicionar playlist e por Modelos.
// Abre em outra thread: enquanto a pessoa escolhe, a tela e os vídeos seguem.

#include "app/App.h"
#include "core/Util.h"

#include <windows.h>
#include <commdlg.h>
#include <objbase.h>

#include <functional>
#include <iterator>
#include <string>
#include <utility>
#include <vector>
#pragma comment(lib, "comdlg32.lib")

namespace dfiptv::ui {

// Só na thread da tela. Uma janela de cada vez.
inline bool g_pickingFile = false;

// `filters`: texto já traduzido e padrão ("*.m3u;*.m3u8"). `done` roda na thread da tela, só se
// a pessoa escolheu; o caminho vem em UTF-8.
inline void pickFile(App& app, const std::vector<std::pair<std::string, std::string>>& filters,
                     std::function<void(const std::string& path)> done) {
    if (g_pickingFile) return;   // clique repetido
    g_pickingFile = true;
    std::wstring filter;
    for (const auto& [label, pattern] : filters)
        filter.append(util::widen(label)).append(1, L'\0').append(util::widen(pattern)).append(1, L'\0');
    app.runAsync([&app, filter = std::move(filter), done = std::move(done)] {
        wchar_t buf[MAX_PATH * 4] = {};
        OPENFILENAMEW ofn{};
        ofn.lStructSize = sizeof(ofn);
        ofn.hwndOwner = static_cast<HWND>(app.nativeWindowHandle());
        ofn.lpstrFilter = filter.c_str();
        ofn.lpstrFile = buf;
        ofn.nMaxFile = static_cast<DWORD>(std::size(buf));
        ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_HIDEREADONLY;
        const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        const std::string path = GetOpenFileNameW(&ofn) ? util::narrow(buf) : "";
        if (SUCCEEDED(com)) CoUninitialize();
        app.post([done, path] {
            g_pickingFile = false;
            if (!path.empty()) done(path);
        });
    });
}

} // namespace dfiptv::ui
