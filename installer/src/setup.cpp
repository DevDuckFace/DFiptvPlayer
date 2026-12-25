// DF IPTV Player setup.
//
// One executable plays three roles:
//   setup.exe                 wizard (or /S for a silent install, /D=<dir>)
//   uninstall.exe /uninstall  removes the program (/S for silent)
// The files to install are appended to the executable by dfiptv-pack (see
// Payload.h); the uninstaller is this same stub without that data.
//
// Installs per user under %LOCALAPPDATA%\Programs, so no administrator rights
// are needed, and registers itself in "Installed apps".

#include "Payload.h"
#include "VlcRuntime.h"

#include <windows.h>
#include <commctrl.h>
#include <compressapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <objbase.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <functional>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using namespace dfiptv::setup;

namespace {

// ---------------------------------------------------------------------------
// Product constants
// ---------------------------------------------------------------------------
constexpr const wchar_t* kAppName     = L"DF IPTV Player";
constexpr const wchar_t* kAppFolder   = L"DFiptvPlayer";
constexpr const wchar_t* kAppExe      = L"DFiptvPlayer.exe";
constexpr const wchar_t* kPublisher   = L"DF";
constexpr const wchar_t* kUninstKey   =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\DFiptvPlayer";
constexpr const wchar_t* kRunningMutex = L"DFiptvPlayerRunning";
constexpr const wchar_t* kManifest    = L"uninstall.dat";
constexpr const wchar_t* kUninstaller = L"uninstall.exe";

// ---------------------------------------------------------------------------
// Strings (English / Brazilian Portuguese, picked from the UI language)
// ---------------------------------------------------------------------------
struct Strings {
    const wchar_t* subtitle;
    const wchar_t* folder;
    const wchar_t* browse;
    const wchar_t* desktop;
    const wchar_t* startMenu;
    const wchar_t* launch;
    const wchar_t* install;
    const wchar_t* update;
    const wchar_t* cancel;
    const wchar_t* finish;
    const wchar_t* space;          // %s = size
    const wchar_t* existing;       // %s = version
    const wchar_t* extracting;     // %s = file
    const wchar_t* preparing;
    const wchar_t* shortcuts;
    const wchar_t* done;
    const wchar_t* cancelled;
    const wchar_t* failed;         // %s = reason
    const wchar_t* running;
    const wchar_t* badPayload;
    const wchar_t* cancelAsk;
    const wchar_t* chooseFolder;
    const wchar_t* uninstallAsk;
    const wchar_t* removeSettings;
    const wchar_t* uninstalled;
    const wchar_t* uninstallTitle;
    const wchar_t* corrupt;        // %s = file
};

const Strings kEn = {
    L"Open IPTV playlists (M3U/M3U8) and watch TV and radio channels.",
    L"Install folder",
    L"Browse...",
    L"Create a desktop shortcut",
    L"Add to the Start menu",
    L"Open DF IPTV Player when setup finishes",
    L"Install",
    L"Update",
    L"Cancel",
    L"Finish",
    L"Space required: %s. During setup, about 280 MB.",
    L"Version %s is installed in this folder and will be updated.",
    L"Installing %s",
    L"Preparing the video engine...",
    L"Creating shortcuts...",
    L"DF IPTV Player is installed.",
    L"Setup was cancelled. Nothing was left behind.",
    L"Setup failed: %s",
    L"DF IPTV Player is running. Close it and click Retry.",
    L"This setup file is damaged or incomplete. Download it again.",
    L"Stop the installation?",
    L"Choose where to install DF IPTV Player",
    L"Remove DF IPTV Player from this computer?",
    L"Also delete your playlists, favorites, settings and logs?",
    L"DF IPTV Player was removed.",
    L"Uninstall DF IPTV Player",
    L"File %s is damaged inside the setup package.",
};

const Strings kPt = {
    L"Abra playlists IPTV (M3U/M3U8) e assista canais de TV e rádio.",
    L"Pasta de instalação",
    L"Procurar...",
    L"Criar atalho na área de trabalho",
    L"Adicionar ao menu Iniciar",
    L"Abrir o DF IPTV Player ao terminar",
    L"Instalar",
    L"Atualizar",
    L"Cancelar",
    L"Concluir",
    L"Espaço necessário: %s. Durante a instalação, cerca de 280 MB.",
    L"A versão %s está instalada nesta pasta e será atualizada.",
    L"Instalando %s",
    L"Preparando o motor de vídeo...",
    L"Criando atalhos...",
    L"O DF IPTV Player foi instalado.",
    L"A instalação foi cancelada. Nada ficou para trás.",
    L"A instalação falhou: %s",
    L"O DF IPTV Player está aberto. Feche-o e clique em Repetir.",
    L"Este instalador está danificado ou incompleto. Baixe-o novamente.",
    L"Interromper a instalação?",
    L"Escolha onde instalar o DF IPTV Player",
    L"Remover o DF IPTV Player deste computador?",
    L"Excluir também suas playlists, favoritos, configurações e registros?",
    L"O DF IPTV Player foi removido.",
    L"Desinstalar o DF IPTV Player",
    L"O arquivo %s está danificado dentro do instalador.",
};

const Strings& S() {
    static const Strings& s =
        PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_PORTUGUESE ? kPt : kEn;
    return s;
}

std::wstring fmt(const wchar_t* pattern, const std::wstring& arg) {
    std::wstring out = pattern;
    const size_t p = out.find(L"%s");
    if (p != std::wstring::npos) out.replace(p, 2, arg);
    return out;
}

// ---------------------------------------------------------------------------
// Small helpers
// ---------------------------------------------------------------------------
std::wstring fromUtf8(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring out(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), out.data(), n);
    return out;
}

std::string toUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string out(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), out.data(), n, nullptr, nullptr);
    return out;
}

std::wstring selfPath() {
    wchar_t buf[MAX_PATH * 2]{};
    GetModuleFileNameW(nullptr, buf, (DWORD)std::size(buf));
    return buf;
}

std::wstring knownFolder(REFKNOWNFOLDERID id) {
    PWSTR p = nullptr;
    std::wstring out;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p))) out = p;
    CoTaskMemFree(p);
    return out;
}

// Disco que o VLC ocupa depois de instalado (DLLs e plugins da lista). Durante a
// instalação há ainda o zip (~83 MB) e o que sai dele (~149 MB), apagados no fim.
constexpr uint64_t kVlcInstalled = 42ull * 1024 * 1024;

std::wstring formatSize(uint64_t bytes) {
    wchar_t buf[64];
    if (bytes >= (1ull << 30)) swprintf_s(buf, L"%.1f GB", bytes / 1073741824.0);
    else                       swprintf_s(buf, L"%.0f MB", bytes / 1048576.0 + 0.5);
    return buf;
}

// A relative path from the package or the manifest must stay inside the
// install folder: no drive, no root, no "..".
bool safeRelative(const std::wstring& rel) {
    if (rel.empty() || rel[0] == L'\\' || rel[0] == L'/' || rel.find(L':') != std::wstring::npos)
        return false;
    for (const auto& part : fs::path(rel))
        if (part == L"..") return false;
    return true;
}

bool appRunning(const std::wstring& dir) {
    if (HANDLE m = OpenMutexW(SYNCHRONIZE, FALSE, kRunningMutex)) {
        CloseHandle(m);
        return true;
    }
    // Older builds have no mutex: an exe that cannot be opened for writing
    // is still loaded.
    const std::wstring exe = dir + L"\\" + kAppExe;
    if (GetFileAttributesW(exe.c_str()) == INVALID_FILE_ATTRIBUTES) return false;
    HANDLE h = CreateFileW(exe.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_SHARING_VIOLATION;
    CloseHandle(h);
    return false;
}

std::wstring regString(HKEY root, const wchar_t* key, const wchar_t* name) {
    wchar_t buf[1024]{};
    DWORD size = sizeof(buf);
    if (RegGetValueW(root, key, name, RRF_RT_REG_SZ, nullptr, buf, &size) != ERROR_SUCCESS)
        return {};
    return buf;
}

std::wstring defaultInstallDir() {
    std::wstring prev = regString(HKEY_CURRENT_USER, kUninstKey, L"InstallLocation");
    if (!prev.empty()) return prev;
    const std::wstring programs = knownFolder(FOLDERID_UserProgramFiles);   // %LOCALAPPDATA%\Programs
    return (programs.empty() ? knownFolder(FOLDERID_LocalAppData) + L"\\Programs" : programs) +
           L"\\" + kAppFolder;
}

std::wstring startMenuLink() { return knownFolder(FOLDERID_Programs) + L"\\" + kAppName + L".lnk"; }
std::wstring desktopLink()   { return knownFolder(FOLDERID_Desktop)  + L"\\" + kAppName + L".lnk"; }

bool createShortcut(const std::wstring& link, const std::wstring& target, const std::wstring& dir) {
    IShellLinkW* sl = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&sl))))
        return false;
    sl->SetPath(target.c_str());
    sl->SetWorkingDirectory(dir.c_str());
    sl->SetIconLocation(target.c_str(), 0);
    sl->SetDescription(S().subtitle);
    IPersistFile* pf = nullptr;
    bool ok = false;
    if (SUCCEEDED(sl->QueryInterface(IID_PPV_ARGS(&pf)))) {
        ok = SUCCEEDED(pf->Save(link.c_str(), TRUE));
        pf->Release();
    }
    sl->Release();
    return ok;
}

// Runs a program hidden and waits for it (bounded).
void runHidden(const std::wstring& exe, const std::wstring& args, DWORD timeoutMs) {
    std::wstring cmd = L"\"" + exe + L"\" " + args;
    STARTUPINFOW si{sizeof(si)};
    si.dwFlags     = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                       nullptr, &si, &pi)) {
        WaitForSingleObject(pi.hProcess, timeoutMs);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
}

void launchApp(const std::wstring& dir) {
    const std::wstring exe = dir + L"\\" + kAppExe;
    ShellExecuteW(nullptr, L"open", exe.c_str(), nullptr, dir.c_str(), SW_SHOWNORMAL);
}

// ---------------------------------------------------------------------------
// Payload reading
// ---------------------------------------------------------------------------
struct Package {
    std::wstring exePath;
    uint64_t     payloadOffset = 0;
    std::string  version;
    uint32_t     fileCount = 0;
    uint64_t     totalRaw  = 0;
    uint64_t     entriesAt = 0;   // file offset of the first entry
};

template <typename T>
bool get(std::ifstream& f, T& v) {
    return (bool)f.read(reinterpret_cast<char*>(&v), sizeof(T));
}

bool openPackage(Package& pkg) {
    pkg.exePath = selfPath();
    std::ifstream f(pkg.exePath, std::ios::binary);
    if (!f) return false;
    f.seekg(0, std::ios::end);
    const uint64_t size = (uint64_t)f.tellg();
    if (size < kFooterSize) return false;
    f.seekg((std::streamoff)(size - kFooterSize));
    char magic[8];
    if (!get(f, pkg.payloadOffset) || !f.read(magic, 8) ||
        std::memcmp(magic, kFooterMagic, 8) != 0 || pkg.payloadOffset >= size)
        return false;

    f.seekg((std::streamoff)pkg.payloadOffset);
    char head[8];
    uint32_t versionLen = 0;
    if (!f.read(head, 8) || std::memcmp(head, kPayloadMagic, 8) != 0 || !get(f, versionLen) ||
        versionLen > 64)
        return false;
    pkg.version.resize(versionLen);
    if (!f.read(pkg.version.data(), versionLen) || !get(f, pkg.fileCount) || !get(f, pkg.totalRaw))
        return false;
    pkg.entriesAt = (uint64_t)f.tellg();
    return true;
}

// ---------------------------------------------------------------------------
// Install
// ---------------------------------------------------------------------------
struct Options {
    std::wstring dir;
    bool desktop   = false;
    bool startMenu = true;
    bool launch    = true;
};

struct Progress {
    std::function<void(double, const std::wstring&)> report;   // fraction 0..1, status line
    std::atomic<bool>* cancel = nullptr;
};

bool install(const Package& pkg, const Options& opt, const Progress& prog, std::wstring& error) {
    const std::wstring dir = opt.dir;
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (!fs::is_directory(dir)) { error = L"cannot create " + dir; return false; }

    const bool upgrade = fs::exists(fs::path(dir) / kManifest);
    std::vector<std::wstring> written;   // for rollback on a fresh install
    auto rollback = [&]() {
        if (upgrade) return;   // never delete a working older install
        for (auto it = written.rbegin(); it != written.rend(); ++it) fs::remove(*it, ec);
        // Directories, deepest first, only when empty.
        std::vector<fs::path> dirs;
        for (const auto& w : written)
            for (fs::path p = fs::path(w).parent_path(); p.wstring().size() > dir.size();
                 p = p.parent_path())
                dirs.push_back(p);
        std::sort(dirs.begin(), dirs.end(),
                  [](const fs::path& a, const fs::path& b) { return a.wstring().size() > b.wstring().size(); });
        for (const auto& d : dirs) fs::remove(d, ec);
        fs::remove(dir, ec);
    };

    std::vector<std::wstring> manifest;

    // The video engine is not in the package: it is fetched from VideoLAN,
    // verified against its published SHA256, and copied in next to the app. An
    // update fetches it again when the installed one is older or lacks plugins
    // this version needs; any other version, even newer, is replaced. Done before touching the app's own files, so a failed
    // download leaves the older version as it was.
    if (!vlcRuntimeCurrent(dir)) {
        std::vector<std::wstring> vlcFiles;
        const bool pt = (&S() == &kPt);
        const bool got = installVlcRuntime(dir, pt, prog.report, prog.cancel, vlcFiles, error);
        for (const auto& rel : vlcFiles) {
            written.push_back((fs::path(dir) / rel).wstring());
            manifest.push_back(rel);
        }
        if (!got) {   // empty error: cancelled
            rollback();
            return false;
        }
    }

    std::ifstream f(pkg.exePath, std::ios::binary);
    f.seekg((std::streamoff)pkg.entriesAt);

    DECOMPRESSOR_HANDLE dec = nullptr;
    if (!CreateDecompressor(COMPRESS_ALGORITHM_LZMS, nullptr, &dec)) {
        error = L"decompressor unavailable";
        rollback();
        return false;
    }

    std::vector<uint8_t> stored, raw;
    uint64_t doneBytes = 0;
    bool ok = true;

    for (uint32_t i = 0; i < pkg.fileCount && ok; ++i) {
        if (prog.cancel && prog.cancel->load()) { error.clear(); ok = false; break; }

        uint16_t pathLen = 0;
        uint64_t rawSize = 0, storedSize = 0;
        uint8_t  method = 0;
        uint32_t crc = 0;
        std::string pathUtf8;
        if (!get(f, pathLen)) { error = S().badPayload; ok = false; break; }
        pathUtf8.resize(pathLen);
        if (!f.read(pathUtf8.data(), pathLen) || !get(f, rawSize) || !get(f, storedSize) ||
            !get(f, method) || !get(f, crc) || storedSize > (1ull << 31) || rawSize > (1ull << 31)) {
            error = S().badPayload;
            ok = false;
            break;
        }
        const std::wstring rel = fromUtf8(pathUtf8);
        if (!safeRelative(rel)) { error = S().badPayload; ok = false; break; }

        stored.resize((size_t)storedSize);
        if (storedSize && !f.read(reinterpret_cast<char*>(stored.data()), (std::streamsize)storedSize)) {
            error = S().badPayload;
            ok = false;
            break;
        }
        if (prog.report) prog.report((double)doneBytes / std::max<uint64_t>(1, pkg.totalRaw),
                                     fmt(S().extracting, rel));

        const uint8_t* data = stored.data();
        if (method == kLzms) {
            raw.resize((size_t)rawSize);
            SIZE_T got = 0;
            if (!Decompress(dec, stored.data(), stored.size(), raw.data(), raw.size(), &got) ||
                got != rawSize) {
                error = fmt(S().corrupt, rel);
                ok = false;
                break;
            }
            data = raw.data();
        } else if (storedSize != rawSize) {
            error = S().badPayload;
            ok = false;
            break;
        }
        if (crc32(data, (size_t)rawSize) != crc) {
            error = fmt(S().corrupt, rel);
            ok = false;
            break;
        }

        const fs::path target = fs::path(dir) / rel;
        fs::create_directories(target.parent_path(), ec);
        // Write next to the target and swap in, so a failure never leaves a
        // half-written file in place of a good one.
        const fs::path tmp = target.wstring() + L".new";
        {
            std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
            if (!out || (rawSize && !out.write(reinterpret_cast<const char*>(data), (std::streamsize)rawSize))) {
                error = L"cannot write " + target.wstring();
                ok = false;
                break;
            }
        }
        if (!MoveFileExW(tmp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            fs::remove(tmp, ec);
            error = L"cannot replace " + target.wstring();
            ok = false;
            break;
        }
        written.push_back(target.wstring());
        manifest.push_back(rel);
        doneBytes += rawSize;
    }
    CloseDecompressor(dec);
    f.close();

    if (!ok) {
        rollback();
        return false;
    }

    // Uninstaller: this stub without the payload.
    {
        std::ifstream self(pkg.exePath, std::ios::binary);
        std::vector<char> stub((size_t)pkg.payloadOffset);
        self.read(stub.data(), (std::streamsize)stub.size());
        std::ofstream out(fs::path(dir) / kUninstaller, std::ios::binary | std::ios::trunc);
        out.write(stub.data(), (std::streamsize)stub.size());
        if (!self || !out) { error = L"cannot write the uninstaller"; rollback(); return false; }
    }
    manifest.push_back(kUninstaller);
    manifest.push_back(kManifest);
    // On an update, files the old version had and this one dropped stay listed
    // so uninstalling still removes them.
    if (upgrade) {
        std::set<std::wstring> known;
        for (const auto& m : manifest) known.insert(fs::path(m).wstring());
        std::ifstream old(fs::path(dir) / kManifest, std::ios::binary);
        std::string line;
        while (std::getline(old, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            const std::wstring rel = fromUtf8(line);
            if (safeRelative(rel) && known.insert(rel).second) manifest.push_back(rel);
        }
    }
    {
        std::ofstream out(fs::path(dir) / kManifest, std::ios::binary | std::ios::trunc);
        for (const auto& m : manifest) out << toUtf8(m) << "\n";
    }

    // Index the VLC plugins once now; without plugins.dat every launch scans
    // every plugin DLL, which costs several seconds.
    const std::wstring cacheGen = dir + L"\\vlc-cache-gen.exe";
    if (fs::exists(cacheGen)) {
        if (prog.report) prog.report(1.0, S().preparing);
        runHidden(cacheGen, L"\"" + dir + L"\\plugins\"", 180000);
    }

    // Versions fetched by the in-app libVLC updater of 1.4.0, which is gone.
    fs::remove_all(fs::path(dir) / L"vlc-update", ec);

    if (prog.report) prog.report(1.0, S().shortcuts);
    const std::wstring exe = dir + L"\\" + kAppExe;
    if (opt.startMenu) createShortcut(startMenuLink(), exe, dir);
    else               fs::remove(startMenuLink(), ec);
    if (opt.desktop)   createShortcut(desktopLink(), exe, dir);

    // An earlier Inno Setup install in this same folder: this install takes
    // over, so drop its "Installed apps" entry and its uninstaller files. Its
    // uninstaller is not run: silently it would answer "yes" to deleting the
    // user's settings.
    {
        const wchar_t* innoKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\"
                                 L"{7C4B1E92-3A6D-4F58-9B21-0D5E8A73C4F1}_is1";
        std::wstring innoDir = regString(HKEY_CURRENT_USER, innoKey, L"InstallLocation");
        while (!innoDir.empty() && (innoDir.back() == L'\\' || innoDir.back() == L'/'))
            innoDir.pop_back();
        if (!innoDir.empty() && _wcsicmp(innoDir.c_str(), dir.c_str()) == 0) {
            for (const wchar_t* leftover : {L"unins000.exe", L"unins000.dat", L"unins000.msg"})
                fs::remove(fs::path(dir) / leftover, ec);
            RegDeleteTreeW(HKEY_CURRENT_USER, innoKey);
        }
    }

    // "Installed apps" entry for the current user.
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kUninstKey, 0, nullptr, 0, KEY_WRITE, nullptr, &key,
                        nullptr) == ERROR_SUCCESS) {
        auto setStr = [&](const wchar_t* name, const std::wstring& v) {
            RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(v.c_str()),
                           (DWORD)((v.size() + 1) * sizeof(wchar_t)));
        };
        auto setDword = [&](const wchar_t* name, DWORD v) {
            RegSetValueExW(key, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&v), sizeof(v));
        };
        const std::wstring uninst = L"\"" + dir + L"\\" + kUninstaller + L"\" /uninstall";
        setStr(L"DisplayName", kAppName);
        setStr(L"DisplayVersion", fromUtf8(pkg.version));
        setStr(L"Publisher", kPublisher);
        setStr(L"DisplayIcon", exe);
        setStr(L"InstallLocation", dir);
        setStr(L"UninstallString", uninst);
        setStr(L"QuietUninstallString", uninst + L" /S");
        setDword(L"EstimatedSize", (DWORD)((pkg.totalRaw + kVlcInstalled) / 1024));
        setDword(L"NoModify", 1);
        setDword(L"NoRepair", 1);
        RegCloseKey(key);
    }
    return true;
}

// ---------------------------------------------------------------------------
// Uninstall
// ---------------------------------------------------------------------------
int uninstall(bool silent) {
    const std::wstring dir = fs::path(selfPath()).parent_path().wstring();

    if (!silent && MessageBoxW(nullptr, S().uninstallAsk, S().uninstallTitle,
                               MB_YESNO | MB_ICONQUESTION) != IDYES)
        return 1;

    while (appRunning(dir)) {
        if (silent) return 2;
        if (MessageBoxW(nullptr, S().running, S().uninstallTitle,
                        MB_RETRYCANCEL | MB_ICONWARNING) != IDRETRY)
            return 1;
    }

    // Only what setup put there is removed; anything the user added stays.
    std::error_code ec;
    std::set<fs::path> dirs;
    std::ifstream list(fs::path(dir) / kManifest, std::ios::binary);
    std::string line;
    const std::wstring self = fs::path(selfPath()).filename().wstring();
    while (std::getline(list, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const std::wstring rel = fromUtf8(line);
        if (!safeRelative(rel)) continue;
        const fs::path p = fs::path(dir) / rel;
        if (_wcsicmp(rel.c_str(), self.c_str()) == 0) continue;   // deleted last
        fs::remove(p, ec);
        for (fs::path d = p.parent_path(); d.wstring().size() > dir.size(); d = d.parent_path())
            dirs.insert(d);
    }
    list.close();
    fs::remove(fs::path(dir) / kManifest, ec);
    fs::remove(fs::path(dir) / L"plugins" / L"plugins.dat", ec);   // written by vlc-cache-gen, not in the manifest
    fs::remove_all(fs::path(dir) / L"vlc-update", ec);   // from the libVLC updater of 1.4.0
    std::vector<fs::path> ordered(dirs.begin(), dirs.end());
    std::sort(ordered.begin(), ordered.end(),
              [](const fs::path& a, const fs::path& b) { return a.wstring().size() > b.wstring().size(); });
    for (const auto& d : ordered) fs::remove(d, ec);   // only succeeds when empty

    fs::remove(startMenuLink(), ec);
    fs::remove(desktopLink(), ec);
    RegDeleteTreeW(HKEY_CURRENT_USER, kUninstKey);

    if (!silent && MessageBoxW(nullptr, S().removeSettings, S().uninstallTitle,
                               MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) == IDYES) {
        const fs::path data = fs::path(knownFolder(FOLDERID_LocalAppData)) / kAppFolder;
        if (data.filename() == kAppFolder) fs::remove_all(data, ec);
    }

    // Before starting cmd: it waits only 2 s, and this exe must be gone by then.
    if (!silent) MessageBoxW(nullptr, S().uninstalled, S().uninstallTitle, MB_OK | MB_ICONINFORMATION);

    // A running exe cannot delete itself: hand that to cmd once we exit.
    std::wstring cmd = L"cmd.exe /c ping 127.0.0.1 -n 3 >nul & del /f /q \"" + selfPath() +
                       L"\" & rmdir \"" + dir + L"\"";
    // cmd must not sit inside the folder it is about to remove.
    wchar_t temp[MAX_PATH]{};
    GetTempPathW(MAX_PATH, temp);
    SetCurrentDirectoryW(temp);
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                       temp, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }

    return 0;
}

// ---------------------------------------------------------------------------
// Wizard window
// ---------------------------------------------------------------------------
enum Id : int {
    kIdDir = 101, kIdBrowse, kIdDesktop, kIdStartMenu, kIdLaunch, kIdInstall, kIdCancel,
    kIdStatus, kIdProgress, kIdInfo,
};
constexpr UINT WM_APP_PROGRESS = WM_APP + 1;
constexpr UINT WM_APP_DONE     = WM_APP + 2;

struct Wizard {
    HWND     hwnd = nullptr;
    HFONT    font = nullptr, titleFont = nullptr;
    HICON    icon = nullptr;
    Package  pkg;
    std::thread worker;
    std::atomic<bool> cancel{false};
    std::mutex   statusMutex;
    std::wstring status;
    std::wstring error;
    bool installing = false;
    bool finished   = false;
    bool succeeded  = false;
    Options opt;
    int  dpi = 96;

    int px(int v) const { return MulDiv(v, dpi, 96); }
};
Wizard g;

HWND child(int id) { return GetDlgItem(g.hwnd, id); }

void setEnabled(bool enabled) {
    for (int id : {kIdDir, kIdBrowse, kIdDesktop, kIdStartMenu, kIdLaunch, kIdInstall})
        EnableWindow(child(id), enabled);
}

std::wstring dirFromEdit() {
    wchar_t buf[MAX_PATH * 2]{};
    GetWindowTextW(child(kIdDir), buf, (int)std::size(buf));
    std::wstring d = buf;
    while (!d.empty() && (d.back() == L'\\' || d.back() == L'/' || d.back() == L' ')) d.pop_back();
    return d;
}

void refreshInfo() {
    std::wstring info = fmt(S().space, formatSize(g.pkg.totalRaw + kVlcInstalled));
    const std::wstring dir = dirFromEdit();
    const std::wstring prevDir = regString(HKEY_CURRENT_USER, kUninstKey, L"InstallLocation");
    const bool isUpgrade = !dir.empty() && _wcsicmp(dir.c_str(), prevDir.c_str()) == 0;
    if (isUpgrade) {
        const std::wstring v = regString(HKEY_CURRENT_USER, kUninstKey, L"DisplayVersion");
        info += L"\n" + fmt(S().existing, v.empty() ? L"?" : v);
    }
    SetWindowTextW(child(kIdInfo), info.c_str());
    SetWindowTextW(child(kIdInstall), isUpgrade ? S().update : S().install);
}

void browseFolder() {
    IFileOpenDialog* dlg = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&dlg))))
        return;
    DWORD flags = 0;
    dlg->GetOptions(&flags);
    dlg->SetOptions(flags | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
    dlg->SetTitle(S().chooseFolder);
    if (SUCCEEDED(dlg->Show(g.hwnd))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dlg->GetResult(&item))) {
            PWSTR path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
                // Picking "C:\Games" installs into "C:\Games\DFiptvPlayer",
                // never loose into the chosen folder.
                std::wstring d = path;
                if (fs::path(d).filename() != kAppFolder) d = (fs::path(d) / kAppFolder).wstring();
                SetWindowTextW(child(kIdDir), d.c_str());
                CoTaskMemFree(path);
            }
            item->Release();
        }
    }
    dlg->Release();
    refreshInfo();
}

void startInstall() {
    g.opt.dir       = dirFromEdit();
    g.opt.desktop   = IsDlgButtonChecked(g.hwnd, kIdDesktop) == BST_CHECKED;
    g.opt.startMenu = IsDlgButtonChecked(g.hwnd, kIdStartMenu) == BST_CHECKED;
    g.opt.launch    = IsDlgButtonChecked(g.hwnd, kIdLaunch) == BST_CHECKED;
    if (g.opt.dir.empty() || !fs::path(g.opt.dir).is_absolute()) {
        MessageBoxW(g.hwnd, S().chooseFolder, kAppName, MB_OK | MB_ICONWARNING);
        return;
    }
    while (appRunning(g.opt.dir)) {
        if (MessageBoxW(g.hwnd, S().running, kAppName, MB_RETRYCANCEL | MB_ICONWARNING) != IDRETRY)
            return;
    }

    g.installing = true;
    g.cancel     = false;
    setEnabled(false);
    ShowWindow(child(kIdProgress), SW_SHOW);
    ShowWindow(child(kIdStatus), SW_SHOW);

    g.worker = std::thread([] {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);   // shortcuts need COM
        Progress prog;
        prog.cancel = &g.cancel;
        prog.report = [](double fraction, const std::wstring& text) {
            {
                std::lock_guard<std::mutex> lock(g.statusMutex);
                g.status = text;
            }
            PostMessageW(g.hwnd, WM_APP_PROGRESS, (WPARAM)(fraction * 1000.0), 0);
        };
        std::wstring error;
        const bool ok = install(g.pkg, g.opt, prog, error);
        {
            std::lock_guard<std::mutex> lock(g.statusMutex);
            g.error = error;
        }
        CoUninitialize();
        PostMessageW(g.hwnd, WM_APP_DONE, ok ? 1 : 0, 0);
    });
}

void layout(HWND hwnd) {
    HINSTANCE inst = GetModuleHandleW(nullptr);
    auto make = [&](const wchar_t* cls, const wchar_t* text, DWORD style, int x, int y, int w, int h,
                    int id, HFONT font, DWORD exStyle = 0) {
        HWND c = CreateWindowExW(exStyle, cls, text, WS_CHILD | WS_VISIBLE | style, g.px(x), g.px(y),
                                 g.px(w), g.px(h), hwnd, (HMENU)(INT_PTR)id, inst, nullptr);
        SendMessageW(c, WM_SETFONT, (WPARAM)font, TRUE);
        return c;
    };
    const std::wstring title = std::wstring(kAppName) + L"  " + fromUtf8(g.pkg.version);
    make(L"STATIC", title.c_str(), SS_LEFT, 84, 22, 440, 30, 0, g.titleFont);
    make(L"STATIC", S().subtitle, SS_LEFT, 84, 54, 450, 40, 0, g.font);

    make(L"STATIC", S().folder, SS_LEFT, 24, 112, 300, 20, 0, g.font);
    make(L"EDIT", defaultInstallDir().c_str(), ES_AUTOHSCROLL | WS_TABSTOP, 24, 134, 404, 26,
         kIdDir, g.font, WS_EX_CLIENTEDGE);
    make(L"BUTTON", S().browse, BS_PUSHBUTTON | WS_TABSTOP, 436, 133, 100, 28, kIdBrowse, g.font);

    make(L"BUTTON", S().startMenu, BS_AUTOCHECKBOX | WS_TABSTOP, 24, 176, 500, 22, kIdStartMenu, g.font);
    make(L"BUTTON", S().desktop, BS_AUTOCHECKBOX | WS_TABSTOP, 24, 202, 500, 22, kIdDesktop, g.font);
    make(L"BUTTON", S().launch, BS_AUTOCHECKBOX | WS_TABSTOP, 24, 228, 500, 22, kIdLaunch, g.font);
    CheckDlgButton(hwnd, kIdStartMenu, BST_CHECKED);
    CheckDlgButton(hwnd, kIdLaunch, BST_CHECKED);
    // Keep the desktop shortcut choice from an earlier install.
    if (GetFileAttributesW(desktopLink().c_str()) != INVALID_FILE_ATTRIBUTES)
        CheckDlgButton(hwnd, kIdDesktop, BST_CHECKED);

    make(L"STATIC", L"", SS_LEFT, 24, 262, 512, 36, kIdInfo, g.font);
    HWND status = make(L"STATIC", L"", SS_LEFT | SS_PATHELLIPSIS, 24, 302, 512, 20, kIdStatus, g.font);
    HWND bar = make(PROGRESS_CLASSW, L"", PBS_SMOOTH, 24, 326, 512, 16, kIdProgress, g.font);
    SendMessageW(bar, PBM_SETRANGE32, 0, 1000);
    ShowWindow(status, SW_HIDE);
    ShowWindow(bar, SW_HIDE);

    make(L"BUTTON", S().install, BS_DEFPUSHBUTTON | WS_TABSTOP, 328, 364, 100, 30, kIdInstall, g.font);
    make(L"BUTTON", S().cancel, BS_PUSHBUTTON | WS_TABSTOP, 436, 364, 100, 30, kIdCancel, g.font);
    refreshInfo();
    SetFocus(child(kIdInstall));
}

LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CREATE:
            g.hwnd = hwnd;
            layout(hwnd);
            return 0;

        case WM_CTLCOLORSTATIC: {
            // Labels and checkboxes on the white page background.
            HDC dc = (HDC)wp;
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, GetSysColor(COLOR_WINDOWTEXT));
            return (LRESULT)GetSysColorBrush(COLOR_WINDOW);
        }

        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(hwnd, &ps);
            if (g.icon)
                DrawIconEx(dc, g.px(24), g.px(24), g.icon, g.px(48), g.px(48), 0, nullptr, DI_NORMAL);
            // Thin rule above the buttons.
            RECT rc;
            GetClientRect(hwnd, &rc);
            RECT line{0, g.px(352), rc.right, g.px(353)};
            FillRect(dc, &line, GetSysColorBrush(COLOR_3DLIGHT));
            EndPaint(hwnd, &ps);
            return 0;
        }

        case WM_COMMAND:
            switch (LOWORD(wp)) {
                case kIdBrowse:
                    browseFolder();
                    return 0;
                case kIdDir:
                    if (HIWORD(wp) == EN_CHANGE) refreshInfo();
                    return 0;
                case kIdInstall:
                    if (g.finished) {
                        if (g.succeeded && g.opt.launch) launchApp(g.opt.dir);
                        DestroyWindow(hwnd);
                    } else if (!g.installing) {
                        startInstall();
                    }
                    return 0;
                case kIdCancel:
                    SendMessageW(hwnd, WM_CLOSE, 0, 0);
                    return 0;
            }
            break;

        case WM_APP_PROGRESS: {
            SendMessageW(child(kIdProgress), PBM_SETPOS, wp, 0);
            std::lock_guard<std::mutex> lock(g.statusMutex);
            SetWindowTextW(child(kIdStatus), g.status.c_str());
            return 0;
        }

        case WM_APP_DONE: {
            if (g.worker.joinable()) g.worker.join();
            g.installing = false;
            g.finished   = true;
            g.succeeded  = wp != 0;
            std::wstring text;
            {
                std::lock_guard<std::mutex> lock(g.statusMutex);
                text = g.succeeded             ? S().done
                     : g.cancel.load() || g.error.empty() ? S().cancelled
                                                          : fmt(S().failed, g.error);
            }
            SendMessageW(child(kIdProgress), PBM_SETPOS, g.succeeded ? 1000 : 0, 0);
            SetWindowTextW(child(kIdStatus), text.c_str());
            SetWindowTextW(child(kIdInstall), S().finish);
            EnableWindow(child(kIdInstall), TRUE);
            EnableWindow(child(kIdCancel), FALSE);
            if (!g.succeeded) {
                // Let the user try again with other settings.
                g.finished = false;
                setEnabled(true);
                EnableWindow(child(kIdCancel), TRUE);
                refreshInfo();
            }
            return 0;
        }

        case WM_CLOSE:
            if (g.installing) {
                if (MessageBoxW(hwnd, S().cancelAsk, kAppName, MB_YESNO | MB_ICONQUESTION) == IDYES)
                    g.cancel = true;   // the worker rolls back and reports done
                return 0;
            }
            DestroyWindow(hwnd);
            return 0;

        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int runWizard(HINSTANCE inst) {
    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_PROGRESS_CLASS | ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);

    g.dpi = (int)GetDpiForSystem();
    NONCLIENTMETRICSW ncm{sizeof(ncm)};
    SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0);
    ncm.lfMessageFont.lfHeight = -g.px(13);
    g.font = CreateFontIndirectW(&ncm.lfMessageFont);
    LOGFONTW tf = ncm.lfMessageFont;
    tf.lfHeight = -g.px(21);
    tf.lfWeight = FW_SEMIBOLD;
    g.titleFont = CreateFontIndirectW(&tf);
    g.icon = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON, g.px(48), g.px(48), 0);

    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc   = wndProc;
    wc.hInstance     = inst;
    wc.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
    wc.lpszClassName = L"DFTSSetup";
    wc.hIcon         = LoadIconW(inst, MAKEINTRESOURCEW(1));
    RegisterClassExW(&wc);

    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT rc{0, 0, g.px(560), g.px(410)};
    AdjustWindowRectExForDpi(&rc, style, FALSE, 0, g.dpi);
    const int w = rc.right - rc.left, h = rc.bottom - rc.top;
    const std::wstring caption = std::wstring(kAppName) + L" - Setup";
    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, caption.c_str(), style,
                                (GetSystemMetrics(SM_CXSCREEN) - w) / 2,
                                (GetSystemMetrics(SM_CYSCREEN) - h) / 2, w, h, nullptr, nullptr,
                                inst, nullptr);
    ShowWindow(hwnd, SW_SHOW);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (IsDialogMessageW(hwnd, &msg)) continue;   // Tab between controls
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (g.worker.joinable()) g.worker.join();
    return g.succeeded ? 0 : 1;
}

} // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    bool silent = false, uninstallMode = false;
    std::wstring dirArg;
    for (int i = 1; i < argc; ++i) {
        const std::wstring a = argv[i];
        if (_wcsicmp(a.c_str(), L"/S") == 0)               silent = true;
        else if (_wcsicmp(a.c_str(), L"/uninstall") == 0)  uninstallMode = true;
        else if (a.size() > 3 && _wcsnicmp(a.c_str(), L"/D=", 3) == 0) dirArg = a.substr(3);
    }
    LocalFree(argv);

    int code = 0;
    if (uninstallMode) {
        code = uninstall(silent);
    } else if (!openPackage(g.pkg)) {
        // The stub on its own (an uninstall.exe started without /uninstall).
        if (fs::exists(fs::path(selfPath()).parent_path() / kManifest)) code = uninstall(silent);
        else {
            if (!silent) MessageBoxW(nullptr, S().badPayload, kAppName, MB_OK | MB_ICONERROR);
            code = 1;
        }
    } else if (silent) {
        Options opt;
        opt.dir = dirArg.empty() ? defaultInstallDir() : dirArg;
        opt.launch = false;
        opt.desktop = GetFileAttributesW(desktopLink().c_str()) != INVALID_FILE_ATTRIBUTES;
        std::wstring error;
        code = (!appRunning(opt.dir) && install(g.pkg, opt, Progress{}, error)) ? 0 : 1;
        if (code != 0 && !error.empty()) {
            // Silent runs have no window: leave the reason where support can read it.
            std::wstring path = knownFolder(FOLDERID_LocalAppData) + L"\\DFiptvPlayer-setup-error.txt";
            std::ofstream out(path, std::ios::binary | std::ios::trunc);
            out << toUtf8(error) << "\r\n";
        }
    } else {
        code = runWizard(inst);
    }
    CoUninitialize();
    return code;
}
