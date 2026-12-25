#include "core/VlcLoader.h"
#include "core/Log.h"
#include "core/Util.h"
#include "player/VlcWaitFix.h"

#include <windows.h>

#include <string>

namespace dfiptv {

bool loadVlc() {
    // Só a pasta do exe: uma pasta vlc-update deixada pelo 1.4.0 é ignorada.
    const std::wstring dir = util::widen(util::exeDir()) + L"\\";
    const auto load = [&](const wchar_t* name) {
        HMODULE m = LoadLibraryExW((dir + name).c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        const DWORD error = GetLastError();   // antes de qualquer outra chamada
        if (!m) LOG_E("não carregou " + util::narrow(name) + " (Windows " + std::to_string(error) + ")");
        return m;
    };
    const HMODULE core = load(L"libvlccore.dll");
    if (!core) return false;
    player::useNativeVlcWaits(core);   // entre as duas DLLs; se não reconhecer a versão, segue sem a correção
    // O delay-load depois encontra a libvlc.dll já carregada pelo nome.
    return load(L"libvlc.dll") != nullptr;
}

} // namespace dfiptv
