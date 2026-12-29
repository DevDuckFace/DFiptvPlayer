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
#include "SubtitlePack.h"
#include "Texts.h"
#include "VlcRuntime.h"
#include "core/Sha256.h"
#include "subtitles/TinyPacks.h"

#include <windows.h>
#include <commctrl.h>
#include <compressapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <tlhelp32.h>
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
#include <regex>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
using namespace dfiptv::setup;
namespace subtitles = dfiptv::subtitles;

namespace {

// ---------------------------------------------------------------------------
// Product constants
// ---------------------------------------------------------------------------
constexpr const wchar_t* kAppName     = L"DF IPTV Player";
constexpr const wchar_t* kAppFolder   = L"DFiptvPlayer";
constexpr const wchar_t* kAppExe      = L"DFiptvPlayer.exe";
constexpr const wchar_t* kPublisher   = L"DF";
// Test builds take these from the environment, so tests do not meet each other or the real app.
const wchar_t* unlessTesting(const wchar_t* real, [[maybe_unused]] const wchar_t* variable) {
#ifdef DFIPTV_SETUP_TEST
    if (const wchar_t* v = _wgetenv(variable)) return v;
#endif
    return real;
}
const wchar_t* const kUninstKey = unlessTesting(
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\DFiptvPlayer", L"DFIPTV_TEST_KEY");
const wchar_t* const kRunningMutex = unlessTesting(L"DFiptvPlayerRunning", L"DFIPTV_TEST_MUTEX");
constexpr const wchar_t* kManifest    = L"uninstall.dat";
constexpr const wchar_t* kUninstaller = L"uninstall.exe";
constexpr const wchar_t* kHelperExe   = L"dfiptv-legenda.exe";   // automatic subtitles, started by the app
constexpr const wchar_t* kServerExe   = L"llama-server.exe";    // translation, started by the helper
constexpr const wchar_t* kTinyExe     = L"dfiptv-tinyasr.exe";  // optional speech program, downloaded in the app
constexpr const wchar_t* kTinyFolder  = L"tinyasr";
constexpr const wchar_t* kLangValue   = L"SetupLanguage";   // in the uninstall key, for the uninstaller
constexpr int kExitNoSubtitles = 3;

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

// Disk VLC takes once installed (DLLs and the listed plugins).
constexpr uint64_t kVlcInstalled = 42ull * 1024 * 1024;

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

fs::path appDataFolder() { return fs::path(knownFolder(FOLDERID_LocalAppData)) / kAppFolder; }

// What the person chose to download in the app: llama.cpp versions ("llama") and TinyASR with
// its languages ("tinyasr"). It can always be downloaded again. Empty if Windows does not
// tell where the folder is.
fs::path downloadsFolder(const wchar_t* name) {
    const fs::path data = appDataFolder();
    return data.filename() == kAppFolder && data.has_parent_path() ? data / name : fs::path();
}
fs::path llamaFolder() { return downloadsFolder(L"llama"); }
fs::path tinyFolder() { return downloadsFolder(kTinyFolder); }

// While a program ends, Windows no longer tells its path, but its files are still held.
bool inUse(const fs::path& exe) {
    HANDLE h = CreateFileW(exe.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    return h == INVALID_HANDLE_VALUE && GetLastError() == ERROR_SHARING_VIOLATION;
}

// The subtitles helper ends with the app that started it, and the translation server and
// TinyASR with the helper. If one is still around, it holds the files setup is about to replace or remove.
// Chosen by full path, never by name alone: the person may have a llama.cpp of their own.
void closeHelper(const std::wstring& dir) {
    struct Place { const wchar_t* exe; fs::path root; };   // <root>\<version>\<exe>
    const std::vector<Place> places{{kServerExe, subtitles::packDir(dir)}, {kServerExe, llamaFolder()}, {kTinyExe, tinyFolder()}};
    auto ours = [&](const fs::path& exe) {
        std::error_code ec;
        if (_wcsicmp(exe.filename().c_str(), kHelperExe) == 0) return fs::equivalent(exe, fs::path(dir) / kHelperExe, ec);
        for (const auto& p : places)
            if (!p.root.empty() && _wcsicmp(exe.filename().c_str(), p.exe) == 0 && fs::equivalent(exe.parent_path().parent_path(), p.root, ec)) return true;
        return false;
    };
    for (const wchar_t* name : {kHelperExe, kServerExe, kTinyExe}) {   // the helper first: the others go with it
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snap == INVALID_HANDLE_VALUE) break;
        PROCESSENTRY32W e{sizeof(e)};
        for (BOOL more = Process32FirstW(snap, &e); more; more = Process32NextW(snap, &e)) {
            if (_wcsicmp(e.szExeFile, name) != 0) continue;
            HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_TERMINATE | SYNCHRONIZE, FALSE, e.th32ProcessID);
            if (!p) continue;
            wchar_t path[1024]{};
            DWORD size = (DWORD)std::size(path);
            if (QueryFullProcessImageNameW(p, 0, path, &size) && ours(path) &&
                WaitForSingleObject(p, 2000) == WAIT_TIMEOUT) {   // it may be ending by itself
                TerminateProcess(p, 1);
                WaitForSingleObject(p, 5000);
            }
            CloseHandle(p);
        }
        CloseHandle(snap);
    }

    // Ending takes a moment (the graphics memory is given back first): wait for the files.
    std::vector<fs::path> files{fs::path(dir) / kHelperExe};
    for (const auto& p : places) {
        std::error_code ec;
        for (fs::directory_iterator it(p.root, ec), end; !ec && it != end; it.increment(ec)) files.push_back(it->path() / p.exe);
    }
    for (int i = 0; i < 100 && std::any_of(files.begin(), files.end(), inUse); ++i) Sleep(100);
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
    sl->SetDescription(tr(Txt::subtitle));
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
// Language
// ---------------------------------------------------------------------------
// "language" in the app's config.json, "" if there is none. The file is written
// by the app as plain JSON; this is the only value setup needs from it.
std::wstring appLanguage() {
    std::ifstream in(appDataFolder() / L"config.json", std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(in)), {});
    std::smatch m;
    static const std::regex re("\"language\"\\s*:\\s*\"([a-z]{2})\"");
    return std::regex_search(text, m, re) ? fromUtf8(m[1].str()) : L"";
}

// Uninstalling: the language of the installation. Otherwise the app's own
// language when it is one of ours, then the language of Windows, then English.
Lang startLanguage(bool uninstalling) {
    Lang lang = systemLang();
    if (uninstalling && langFromCode(regString(HKEY_CURRENT_USER, kUninstKey, kLangValue), lang)) return lang;
    langFromCode(appLanguage(), lang);
    return lang;
}

// The app starts in the language picked here. Never for someone who already uses it.
void passLanguageToApp() {
    std::error_code ec;
    const fs::path data = appDataFolder();
    if (fs::exists(data / L"config.json", ec) || fs::exists(data / L"playlists.json", ec)) return;
    fs::create_directories(data, ec);
    std::ofstream(data / L"config.json", std::ios::binary)
        << "{\n  \"configVersion\": 2,\n  \"language\": \"" << toUtf8(kLangs[static_cast<size_t>(g_lang)].code) << "\"\n}";
}

// A question with our own button texts: MessageBox would use the language of
// Windows. Returns the index of the button; closing the box is the last one.
int ask(HWND parent, Txt title, Txt text, PCWSTR icon, std::initializer_list<Txt> labels, int defaultButton = 0) {
    std::vector<TASKDIALOG_BUTTON> buttons;
    for (Txt t : labels) buttons.push_back({1000 + (int)buttons.size(), tr(t)});
    TASKDIALOGCONFIG c{sizeof c};
    c.hwndParent         = parent;
    c.hInstance          = GetModuleHandleW(nullptr);
    c.dwFlags            = TDF_ALLOW_DIALOG_CANCELLATION | TDF_POSITION_RELATIVE_TO_WINDOW;
    c.pszWindowTitle     = tr(title);
    c.pszMainIcon        = icon;
    c.pszContent         = tr(text);
    c.cButtons           = (UINT)buttons.size();
    c.pButtons           = buttons.data();
    c.nDefaultButton     = 1000 + defaultButton;
    int pressed = 0;
    TaskDialogIndirect(&c, &pressed, nullptr, nullptr);
    return pressed >= 1000 ? pressed - 1000 : (int)buttons.size() - 1;
}

std::wstring speedText(double bytesPerSecond) {
    return bytesPerSecond >= 1048576 ? sizeText((uint64_t)bytesPerSecond)
                                     : std::to_wstring((int)(bytesPerSecond / 1024)) + (g_lang == Lang::Ru ? L"\u00A0КБ" : L"\u00A0KB");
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
    bool subtitles = true;
    bool langChosen = false;   // picked by hand (or /LANG): a new install passes it to the app
};

// Copies `from` to `to`, or only reads it when `to` is empty. True if the content is the expected one.
bool copyVerified(const fs::path& from, const fs::path& to, uint64_t bytes, const std::string& sha256) {
    std::error_code ec;
    if (fs::file_size(from, ec) != bytes || ec) return false;
    std::ifstream in(from, std::ios::binary);
    std::ofstream out;
    if (!to.empty()) out.open(to, std::ios::binary | std::ios::trunc);
    dfiptv::Sha256 sha;
    if (!sha.open()) return false;
    std::vector<char> buf(1 << 16);
    uint64_t done = 0;
    while (in.read(buf.data(), (std::streamsize)buf.size()), in.gcount() > 0) {
        if (!sha.update(buf.data(), (size_t)in.gcount())) return false;
        if (!to.empty() && !out.write(buf.data(), in.gcount())) return false;
        done += (uint64_t)in.gcount();
    }
    if (!to.empty()) { out.close(); if (!out) return false; }
    return done == bytes && sha.finish() == sha256;
}

// TinyASR is a separate, optional program (GPL) that the app downloads only when asked. If its
// file is next to setup and is the one this version expects, a copy goes to <app>\tinyasr, so the
// app does not need to download it. Missing or different: nothing happens, and nothing is said.
void takeTinyProgram(const std::wstring& dir) {
    std::string sha256 = subtitles::kTinyZipSha256;
    uint64_t    bytes  = subtitles::kTinyZipBytes;
#ifdef DFIPTV_SETUP_TEST
    if (const wchar_t* v = _wgetenv(L"DFIPTV_TEST_TINY")) {   // "sha256|bytes"
        const std::string t = toUtf8(v);
        sha256 = t.substr(0, 64);
        bytes  = std::strtoull(t.c_str() + 65, nullptr, 10);
    }
#endif
    std::error_code ec;
    const fs::path folder = fs::path(dir) / kTinyFolder, to = folder / subtitles::kTinyZip;
    if (fs::exists(to, ec)) {
        if (copyVerified(to, {}, bytes, sha256)) return;
        fs::remove(to, ec);   // from another version: the app would refuse it
    }
    const fs::path from = fs::path(selfPath()).parent_path() / subtitles::kTinyZip;
    if (sha256.size() == 64 && fs::exists(from, ec)) {
        fs::create_directories(folder, ec);
        const fs::path part = to.wstring() + L".part";
        if (!copyVerified(from, part, bytes, sha256) || !MoveFileExW(part.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING)) fs::remove(part, ec);
    }
    fs::remove(folder, ec);   // only succeeds when empty
}

struct Progress {
    std::function<void(double, const std::wstring&)> report;   // fraction 0..1, status line
    std::atomic<bool>* cancel = nullptr;
};

bool install(const Package& pkg, const Options& opt, const Progress& prog, std::wstring& error) {
    const std::wstring dir = opt.dir;
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (!fs::is_directory(dir)) { error = tr(Txt::cannotWrite, {dir}); return false; }

    closeHelper(dir);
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
        const bool got = installVlcRuntime(dir, prog.report, prog.cancel, vlcFiles, error);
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
        error = tr(Txt::cannotUnpack);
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
        if (!get(f, pathLen)) { error = tr(Txt::badPayload); ok = false; break; }
        pathUtf8.resize(pathLen);
        if (!f.read(pathUtf8.data(), pathLen) || !get(f, rawSize) || !get(f, storedSize) ||
            !get(f, method) || !get(f, crc) || storedSize > (1ull << 31) || rawSize > (1ull << 31)) {
            error = tr(Txt::badPayload);
            ok = false;
            break;
        }
        const std::wstring rel = fromUtf8(pathUtf8);
        if (!safeRelative(rel)) { error = tr(Txt::badPayload); ok = false; break; }

        stored.resize((size_t)storedSize);
        if (storedSize && !f.read(reinterpret_cast<char*>(stored.data()), (std::streamsize)storedSize)) {
            error = tr(Txt::badPayload);
            ok = false;
            break;
        }
        if (prog.report) prog.report((double)doneBytes / std::max<uint64_t>(1, pkg.totalRaw),
                                     tr(Txt::extracting, {rel}));

        const uint8_t* data = stored.data();
        if (method == kLzms) {
            raw.resize((size_t)rawSize);
            SIZE_T got = 0;
            if (!Decompress(dec, stored.data(), stored.size(), raw.data(), raw.size(), &got) ||
                got != rawSize) {
                error = tr(Txt::badPayload);
                ok = false;
                break;
            }
            data = raw.data();
        } else if (storedSize != rawSize) {
            error = tr(Txt::badPayload);
            ok = false;
            break;
        }
        if (crc32(data, (size_t)rawSize) != crc) {
            error = tr(Txt::badPayload);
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
                error = tr(Txt::cannotWrite, {target.wstring()});
                ok = false;
                break;
            }
        }
        if (!MoveFileExW(tmp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            fs::remove(tmp, ec);
            error = tr(Txt::cannotWrite, {target.wstring()});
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
        if (!self || !out) { error = tr(Txt::cannotWrite, {kUninstaller}); rollback(); return false; }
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
        if (prog.report) prog.report(1.0, tr(Txt::preparing));
        runHidden(cacheGen, L"\"" + dir + L"\\plugins\"", 180000);
    }

    // Versions fetched by the in-app libVLC updater of 1.4.0, which is gone.
    fs::remove_all(fs::path(dir) / L"vlc-update", ec);

    takeTinyProgram(dir);

    if (prog.report) prog.report(1.0, tr(Txt::shortcuts));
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
        setStr(kLangValue, kLangs[static_cast<size_t>(g_lang)].code);
        setStr(L"UninstallString", uninst);
        setStr(L"QuietUninstallString", uninst + L" /S");
        setDword(L"EstimatedSize", (DWORD)((pkg.totalRaw + kVlcInstalled) / 1024));
        setDword(L"NoModify", 1);
        setDword(L"NoRepair", 1);
        RegCloseKey(key);
    }
    if (!upgrade && opt.langChosen) passLanguageToApp();
    return true;
}

// Test builds only (cmake -DDFIPTV_SETUP_TEST=ON): small files from a local server.
PackOptions packOptions() {
    PackOptions o;
#ifdef DFIPTV_SETUP_TEST
    o.allowHttp    = true;
    o.stallSeconds = 6;
    if (const wchar_t* v = _wgetenv(L"DFIPTV_TEST_RETRY_SCALE")) o.retryScale = _wtof(v);
#endif
    return o;
}

std::wstring packError(const Status& s) {
    switch (s.error) {
        case Error::None:         return {};
        case Error::NoConnection: return tr(Txt::errNoConnection, {fromUtf8(s.host)});
        case Error::Interrupted:  return tr(Txt::errInterrupted);
        case Error::Certificate:  return tr(Txt::errCertificate);
        case Error::Server:       return tr(Txt::errServer, {std::to_wstring(s.httpStatus)});
        case Error::WrongContent: return tr(Txt::errWrongContent);
        case Error::NoSpace:      return tr(Txt::errNoSpace, {sizeText(s.needBytes > s.freeBytes ? s.needBytes - s.freeBytes : 0, true)});
        case Error::Corrupt:      return tr(Txt::errCorrupt);
        case Error::Busy:         return tr(Txt::errBusy);
        case Error::Disk:
        case Error::Extract:      return tr(Txt::errDisk);
    }
    return {};
}

// The automatic subtitles package, after the app is in place: a failure here
// leaves the app working without them. Empty error: cancelled.
bool installSubtitles(const std::wstring& dir, const Progress& prog, std::wstring& error) {
    SubtitlePack pack(dir, subtitles::packItems(), packOptions());
    pack.start();
    for (;;) {
        const Status s = pack.status();
        if (prog.cancel && prog.cancel->load()) pack.cancel();
        if (!s.busy()) {
            error = packError(s);
            return s.state == State::Ready && s.error == Error::None;
        }
        if (prog.report) {
            const double done = s.totalBytes ? (double)s.doneBytes / (double)s.totalBytes : 0;
            if (s.state == State::Verifying) {
                prog.report(s.verifyFraction, tr(Txt::packVerify, {std::to_wstring((int)(s.verifyFraction * 100))}));
            } else if (s.state == State::Installing) {
                prog.report(done, tr(Txt::packInstall));
            } else if (s.state == State::Waiting) {
                prog.report(done, tr(Txt::packWaiting, {packError(s), std::to_wstring(s.retryInSeconds)}));
            } else if (s.idleSeconds > 0) {
                prog.report(done, tr(Txt::noData, {std::to_wstring(s.idleSeconds), std::to_wstring(s.retryInSeconds)}));
            } else {
                std::wstring text = tr(Txt::packDownload, {sizeText(s.doneBytes), sizeText(s.totalBytes)});
                if (s.bytesPerSecond > 1) {
                    const int minutes = (int)((double)(s.totalBytes - s.doneBytes) / s.bytesPerSecond / 60);
                    const std::wstring left = minutes < 1    ? tr(Txt::leftSeconds)
                                              : minutes < 60 ? tr(Txt::leftMinutes, {std::to_wstring(minutes)})
                                                             : tr(Txt::leftHours, {std::to_wstring(minutes / 60), std::to_wstring(minutes % 60)});
                    text += tr(Txt::packSpeed, {speedText(s.bytesPerSecond), left});
                }
                prog.report(done, text);
            }
        }
        Sleep(150);
    }
}

// ---------------------------------------------------------------------------
// Uninstall
// ---------------------------------------------------------------------------
int uninstall(bool silent) {
    const std::wstring dir = fs::path(selfPath()).parent_path().wstring();

    if (!silent && ask(nullptr, Txt::uninstallTitle, Txt::uninstallAsk, nullptr, {Txt::yes, Txt::no}) != 0) return 1;

    while (appRunning(dir)) {
        if (silent) return 2;
        if (ask(nullptr, Txt::uninstallTitle, Txt::running, TD_WARNING_ICON, {Txt::retry, Txt::cancel}) != 0) return 1;
    }

    closeHelper(dir);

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
    // Automatic subtitles, 2 GB, and what was downloaded in the app: llama.cpp versions, TinyASR and its languages.
    for (const auto& folder : {subtitles::packDir(dir), llamaFolder(), tinyFolder(), fs::path(dir) / kTinyFolder}) {
        for (int i = 0; i < 40 && !folder.empty(); ++i) {   // an antivirus may hold a file
            fs::remove_all(folder, ec);
            if (!fs::exists(folder, ec)) break;
            Sleep(250);
        }
    }
    fs::remove(subtitles::packDir(dir).wstring() + L".trava", ec);
    std::vector<fs::path> ordered(dirs.begin(), dirs.end());
    std::sort(ordered.begin(), ordered.end(),
              [](const fs::path& a, const fs::path& b) { return a.wstring().size() > b.wstring().size(); });
    for (const auto& d : ordered) fs::remove(d, ec);   // only succeeds when empty

    // Channel pictures the app keeps in %TEMP%. It makes them again if it comes back.
    if (const fs::path temp = fs::temp_directory_path(ec); !ec) {
        fs::remove_all(temp / kAppFolder / L"thumbs", ec);
        fs::remove(temp / kAppFolder, ec);   // only succeeds when empty
    }

    fs::remove(startMenuLink(), ec);
    fs::remove(desktopLink(), ec);
    RegDeleteTreeW(HKEY_CURRENT_USER, kUninstKey);

    if (!silent && ask(nullptr, Txt::uninstallTitle, Txt::removeSettings, TD_WARNING_ICON, {Txt::yes, Txt::no}, 1) == 0) {
        const fs::path data = appDataFolder();
        if (data.filename() == kAppFolder && data.has_parent_path()) fs::remove_all(data, ec);
    }

    // Before starting cmd: it gives up after some 20 s, and this exe must be gone by then.
    if (!silent) ask(nullptr, Txt::uninstallTitle, Txt::uninstalled, TD_INFORMATION_ICON, {Txt::ok});

    // A running exe cannot delete itself: hand that to cmd once we exit.
    // It tries for a while: an antivirus may still hold the file.
    std::wstring cmd = L"cmd.exe /c for /l %i in (1,1,20) do if exist \"" + selfPath() +
                       L"\" (ping 127.0.0.1 -n 2 >nul & del /f /q \"" + selfPath() + L"\" & rmdir \"" + dir + L"\")";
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
    kIdStatus, kIdProgress, kIdInfo, kIdLang, kIdSubtitles, kIdNote, kIdSubtitle, kIdFolder, kIdTitle,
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
    std::atomic<bool> appDone{false};   // the app is installed; only the subtitles remain
    std::mutex   statusMutex;
    std::wstring status;
    std::wstring error;                 // why setup failed, or why there are no subtitles
    bool installing = false;
    bool finished   = false;
    bool upgraded   = false;
    Options opt;
    int  dpi = 96;

    int px(int v) const { return MulDiv(v, dpi, 96); }
};
Wizard g;

constexpr int kWidth = 600, kHeight = 524, kRule = 466;   // client area at 96 dpi

HWND child(int id) { return GetDlgItem(g.hwnd, id); }

void setEnabled(bool enabled) {
    for (int id : {kIdDir, kIdBrowse, kIdDesktop, kIdStartMenu, kIdLaunch, kIdSubtitles, kIdLang, kIdInstall})
        EnableWindow(child(id), enabled);
}

std::wstring dirFromEdit() {
    wchar_t buf[MAX_PATH * 2]{};
    GetWindowTextW(child(kIdDir), buf, (int)std::size(buf));
    std::wstring d = buf;
    while (!d.empty() && (d.back() == L'\\' || d.back() == L'/' || d.back() == L' ')) d.pop_back();
    return d;
}

bool checked(int id) { return IsDlgButtonChecked(g.hwnd, id) == BST_CHECKED; }

// Space for the app and VLC, zip and extraction included, when VLC must be fetched.
uint64_t appSpace(const std::wstring& dir) { return vlcRuntimeCurrent(dir) ? 20ull << 20 : 300ull << 20; }

// Buttons as wide as their text needs, lined up from the right edge.
void placeButtons() {
    HDC dc = GetDC(g.hwnd);
    const HGDIOBJ old = SelectObject(dc, g.font);
    auto width = [&](int id) {
        wchar_t text[128]{};
        GetWindowTextW(child(id), text, (int)std::size(text));
        SIZE size{};
        GetTextExtentPoint32W(dc, text, (int)wcslen(text), &size);
        return std::max(g.px(100), (int)size.cx + g.px(28));
    };
    int right = g.px(kWidth - 24);
    for (int id : {kIdCancel, kIdInstall}) {
        const int w = width(id);
        SetWindowPos(child(id), nullptr, right - w, g.px(kRule + 14), w, g.px(30), SWP_NOZORDER);
        right -= w + g.px(8);
    }
    const int w = width(kIdBrowse), x = g.px(kWidth - 24) - w;
    SetWindowPos(child(kIdBrowse), nullptr, x, g.px(133), w, g.px(28), SWP_NOZORDER);
    SetWindowPos(child(kIdDir), nullptr, g.px(24), g.px(134), x - g.px(32), g.px(26), SWP_NOZORDER);
    SelectObject(dc, old);
    ReleaseDC(g.hwnd, dc);
}

// Everything that depends on the folder, the subtitles box or the language.
void refreshInfo() {
    const std::wstring dir = dirFromEdit();
    const bool absolute = fs::path(dir).is_absolute();
    const Status pack = SubtitlePack(absolute ? dir : defaultInstallDir(), subtitles::packItems(), packOptions()).status();
    const uint64_t left = pack.totalBytes - pack.doneBytes;
    SetWindowTextW(child(kIdSubtitles), left ? tr(Txt::subtitles, {sizeText(left, true)}).c_str() : tr(Txt::subtitlesReady));

    std::wstring info = tr(Txt::space, {sizeText(appSpace(dir) + (checked(kIdSubtitles) ? pack.needBytes : 0), true), sizeText(pack.freeBytes)});
    const std::wstring prevDir = regString(HKEY_CURRENT_USER, kUninstKey, L"InstallLocation");
    const bool isUpgrade = !dir.empty() && _wcsicmp(dir.c_str(), prevDir.c_str()) == 0;
    if (isUpgrade) {
        const std::wstring v = regString(HKEY_CURRENT_USER, kUninstKey, L"DisplayVersion");
        info += L"\n" + tr(Txt::existing, {v.empty() ? L"?" : v});
    }
    SetWindowTextW(child(kIdInfo), info.c_str());
    if (!g.finished) SetWindowTextW(child(kIdInstall), tr(isUpgrade ? Txt::update : Txt::install));
    placeButtons();
}

// Segoe UI has Portuguese and Russian. For Chinese, Windows in another language
// would mix glyphs of several fonts, so take the Chinese one it ships with.
void applyFonts() {
    NONCLIENTMETRICSW ncm{sizeof(ncm)};
    SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0);
    LOGFONTW lf = ncm.lfMessageFont;
    if (g_lang == Lang::Zh) wcscpy_s(lf.lfFaceName, L"Microsoft YaHei UI");
    lf.lfHeight = -g.px(13);
    const HFONT old = std::exchange(g.font, CreateFontIndirectW(&lf));
    for (HWND c = GetWindow(g.hwnd, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT))
        if (GetDlgCtrlID(c) != kIdTitle) SendMessageW(c, WM_SETFONT, (WPARAM)g.font, TRUE);
    if (old) DeleteObject(old);
}

void applyLanguage() {
    applyFonts();
    SetWindowTextW(g.hwnd, tr(Txt::windowTitle));
    for (auto [id, text] : {std::pair{kIdSubtitle, Txt::subtitle}, {kIdFolder, Txt::folder}, {kIdBrowse, Txt::browse},
                            {kIdStartMenu, Txt::startMenu}, {kIdDesktop, Txt::desktop}, {kIdLaunch, Txt::launch},
                            {kIdNote, Txt::subtitlesNote}, {kIdCancel, Txt::cancel}})
        SetWindowTextW(child(id), tr(text));
    SetWindowTextW(child(kIdStatus), L"");   // from an earlier try, in the other language
    refreshInfo();
}

void browseFolder() {
    IFileOpenDialog* dlg = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&dlg))))
        return;
    DWORD flags = 0;
    dlg->GetOptions(&flags);
    dlg->SetOptions(flags | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
    dlg->SetTitle(tr(Txt::chooseFolder));
    dlg->SetOkButtonLabel(tr(Txt::chooseThis));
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

// Starts the worker: the app (unless it is already in place), then the subtitles.
void run() {
    g.installing = true;
    g.finished   = false;
    g.cancel     = false;
    setEnabled(false);
    SetWindowTextW(child(kIdCancel), tr(Txt::cancel));
    placeButtons();
    SetWindowTextW(child(kIdStatus), L"");
    ShowWindow(child(kIdProgress), SW_SHOW);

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
        bool ok = g.appDone || install(g.pkg, g.opt, prog, error);
        if (ok) {
            g.appDone = true;
            if (g.opt.subtitles) ok = installSubtitles(g.opt.dir, prog, error);
        }
        {
            std::lock_guard<std::mutex> lock(g.statusMutex);
            g.error = error;
        }
        CoUninitialize();
        PostMessageW(g.hwnd, WM_APP_DONE, ok ? 1 : 0, 0);
    });
}

void startInstall() {
    g.opt.dir       = dirFromEdit();
    g.opt.desktop   = checked(kIdDesktop);
    g.opt.startMenu = checked(kIdStartMenu);
    g.opt.launch    = checked(kIdLaunch);
    g.opt.subtitles = checked(kIdSubtitles);
    if (g.opt.dir.empty() || !fs::path(g.opt.dir).is_absolute()) {
        ask(g.hwnd, Txt::windowTitle, Txt::chooseFolder, TD_WARNING_ICON, {Txt::ok});
        return;
    }
    while (appRunning(g.opt.dir))
        if (ask(g.hwnd, Txt::windowTitle, Txt::running, TD_WARNING_ICON, {Txt::retry, Txt::cancel}) != 0) return;
    if (g.opt.subtitles) {
        const Status pack = SubtitlePack(g.opt.dir, subtitles::packItems(), packOptions()).status();
        if (pack.needBytes && pack.freeBytes < pack.needBytes + appSpace(g.opt.dir)) {
            if (ask(g.hwnd, Txt::windowTitle, Txt::noSpaceAsk, TD_WARNING_ICON, {Txt::yes, Txt::no}, 1) != 0) return;
            g.opt.subtitles = false;
            CheckDlgButton(g.hwnd, kIdSubtitles, BST_UNCHECKED);
        }
    }
    g.upgraded = fs::exists(fs::path(g.opt.dir) / kManifest);
    run();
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
    const int full = kWidth - 48;
    const std::wstring title = std::wstring(kAppName) + L"  " + fromUtf8(g.pkg.version);
    make(L"STATIC", title.c_str(), SS_LEFT | SS_NOPREFIX, 84, 22, 350, 30, kIdTitle, g.titleFont);
    HWND langs = make(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, kWidth - 24 - 120, 24, 120, 200, kIdLang, g.font);
    for (const auto& l : kLangs) SendMessageW(langs, CB_ADDSTRING, 0, (LPARAM)l.name);
    SendMessageW(langs, CB_SETCURSEL, (WPARAM)g_lang, 0);
    make(L"STATIC", L"", SS_LEFT | SS_NOPREFIX, 84, 58, kWidth - 24 - 84, 40, kIdSubtitle, g.font);

    make(L"STATIC", L"", SS_LEFT | SS_NOPREFIX, 24, 112, 400, 20, kIdFolder, g.font);
    make(L"EDIT", defaultInstallDir().c_str(), ES_AUTOHSCROLL | WS_TABSTOP, 24, 134, 404, 26,
         kIdDir, g.font, WS_EX_CLIENTEDGE);
    make(L"BUTTON", L"", BS_PUSHBUTTON | WS_TABSTOP, 436, 133, 100, 28, kIdBrowse, g.font);

    make(L"BUTTON", L"", BS_AUTOCHECKBOX | WS_TABSTOP, 24, 174, full, 22, kIdStartMenu, g.font);
    make(L"BUTTON", L"", BS_AUTOCHECKBOX | WS_TABSTOP, 24, 200, full, 22, kIdDesktop, g.font);
    make(L"BUTTON", L"", BS_AUTOCHECKBOX | WS_TABSTOP, 24, 226, full, 22, kIdLaunch, g.font);
    make(L"BUTTON", L"", BS_AUTOCHECKBOX | WS_TABSTOP, 24, 252, full, 22, kIdSubtitles, g.font);
    make(L"STATIC", L"", SS_LEFT | SS_NOPREFIX, 42, 275, full - 18, 38, kIdNote, g.font);
    CheckDlgButton(hwnd, kIdStartMenu, BST_CHECKED);
    CheckDlgButton(hwnd, kIdLaunch, BST_CHECKED);
    CheckDlgButton(hwnd, kIdSubtitles, g.opt.subtitles ? BST_CHECKED : BST_UNCHECKED);
    // Keep the desktop shortcut choice from an earlier install.
    if (GetFileAttributesW(desktopLink().c_str()) != INVALID_FILE_ATTRIBUTES)
        CheckDlgButton(hwnd, kIdDesktop, BST_CHECKED);

    make(L"STATIC", L"", SS_LEFT | SS_NOPREFIX, 24, 324, full, 38, kIdInfo, g.font);
    make(L"STATIC", L"", SS_LEFT | SS_NOPREFIX, 24, 370, full, 66, kIdStatus, g.font);   // up to 3 lines
    HWND bar = make(PROGRESS_CLASSW, L"", PBS_SMOOTH, 24, 440, full, 14, kIdProgress, g.font);
    SendMessageW(bar, PBM_SETRANGE32, 0, 1000);
    ShowWindow(bar, SW_HIDE);

    make(L"BUTTON", L"", BS_DEFPUSHBUTTON | WS_TABSTOP, 328, kRule + 14, 100, 30, kIdInstall, g.font);
    make(L"BUTTON", L"", BS_PUSHBUTTON | WS_TABSTOP, 436, kRule + 14, 100, 30, kIdCancel, g.font);
    applyLanguage();
    SetFocus(child(kIdInstall));
}

void onDone(bool ok) {
    if (g.worker.joinable()) g.worker.join();
    g.installing = false;
    std::wstring error;
    {
        std::lock_guard<std::mutex> lock(g.statusMutex);
        error = g.error;
    }
    SendMessageW(child(kIdProgress), PBM_SETPOS, ok ? 1000 : 0, 0);
    if (g.appDone) {
        // Installed. Without the subtitles, Cancel becomes "Try again".
        g.finished = true;
        SetWindowTextW(child(kIdStatus), ok ? tr(Txt::done) : tr(Txt::doneNoPack, {error.empty() ? tr(Txt::packStopped) : error}).c_str());
        SetWindowTextW(child(kIdInstall), tr(Txt::finish));
        SetWindowTextW(child(kIdCancel), tr(ok ? Txt::cancel : Txt::retry));
        EnableWindow(child(kIdInstall), TRUE);
        EnableWindow(child(kIdCancel), !ok);
        placeButtons();
        SetFocus(child(kIdInstall));
        return;
    }
    // Let the user try again with other settings.
    setEnabled(true);
    refreshInfo();
    SetWindowTextW(child(kIdStatus), !error.empty() ? tr(Txt::failed, {error}).c_str() : tr(g.upgraded ? Txt::cancelledUpdate : Txt::cancelled));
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
            SetTextColor(dc, GetSysColor((HWND)lp == child(kIdNote) ? COLOR_GRAYTEXT : COLOR_WINDOWTEXT));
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
            RECT line{0, g.px(kRule), rc.right, g.px(kRule + 1)};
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
                case kIdSubtitles:
                    refreshInfo();
                    return 0;
                case kIdLang:
                    if (HIWORD(wp) == CBN_SELCHANGE) {
                        g_lang = static_cast<Lang>(SendMessageW((HWND)lp, CB_GETCURSEL, 0, 0));
                        g.opt.langChosen = true;
                        applyLanguage();
                    }
                    return 0;
                case kIdInstall:
                    if (g.finished) DestroyWindow(hwnd);
                    else if (!g.installing) startInstall();
                    return 0;
                case kIdCancel:
                    if (g.finished) run();   // "Try again": only the subtitles
                    else SendMessageW(hwnd, WM_CLOSE, 0, 0);
                    return 0;
            }
            break;

        case WM_APP_PROGRESS: {
            if (!g.installing) return 0;
            SendMessageW(child(kIdProgress), PBM_SETPOS, wp, 0);
            std::lock_guard<std::mutex> lock(g.statusMutex);
            wchar_t shown[1024]{};
            GetWindowTextW(child(kIdStatus), shown, (int)std::size(shown));
            if (g.status != shown) SetWindowTextW(child(kIdStatus), g.status.c_str());   // no flicker
            return 0;
        }

        case WM_APP_DONE:
            onDone(wp != 0);
            return 0;

        case WM_CLOSE:
            if (g.installing) {
                if (ask(hwnd, Txt::windowTitle, g.appDone ? Txt::cancelPackAsk : Txt::cancelAsk, TD_WARNING_ICON,
                        {Txt::yes, Txt::no}, 1) == 0)
                    g.cancel = true;   // the worker stops, rolls back if needed, and reports done
                return 0;
            }
            DestroyWindow(hwnd);
            return 0;

        case WM_DESTROY:
            if (g.appDone && g.opt.launch) launchApp(g.opt.dir);
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int runWizard(HINSTANCE inst, int scale) {
    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_PROGRESS_CLASS | ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);

    g.dpi = scale > 0 ? 96 * scale / 100 : (int)GetDpiForSystem();
    NONCLIENTMETRICSW ncm{sizeof(ncm)};
    SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0);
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

    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN;
    RECT rc{0, 0, g.px(kWidth), g.px(kHeight)};
    AdjustWindowRectExForDpi(&rc, style, FALSE, 0, g.dpi);
    const int w = rc.right - rc.left, h = rc.bottom - rc.top;
    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, tr(Txt::windowTitle), style,
                                (GetSystemMetrics(SM_CXSCREEN) - w) / 2,
                                std::max(0, (GetSystemMetrics(SM_CYSCREEN) - h) / 2), w, h, nullptr, nullptr,
                                inst, nullptr);
    ShowWindow(hwnd, SW_SHOW);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (IsDialogMessageW(hwnd, &msg)) continue;   // Tab between controls
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (g.worker.joinable()) g.worker.join();
    return !g.appDone ? 1 : g.error.empty() && !g.cancel ? 0 : kExitNoSubtitles;
}

} // namespace

// Command line:
//   /S               silent
//   /D=<dir>         install folder
//   /LANG=pt|en|zh|ru
//   /SUBTITLES=yes|no   silent default: only when they are already there, complete or not
// Exit code: 0 done, 1 not installed, 3 installed without the subtitles.
int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    bool silent = false, uninstallMode = false;
    std::wstring dirArg, langArg, subtitlesArg;
    int scale = 0;
    auto value = [](const std::wstring& a, const wchar_t* name, std::wstring& out) {
        const size_t n = wcslen(name);
        if (a.size() <= n || _wcsnicmp(a.c_str(), name, n) != 0) return false;
        out = a.substr(n);
        return true;
    };
    for (int i = 1; i < argc; ++i) {
        const std::wstring a = argv[i];
        std::wstring v;
        if (_wcsicmp(a.c_str(), L"/S") == 0)               silent = true;
        else if (_wcsicmp(a.c_str(), L"/uninstall") == 0)  uninstallMode = true;
        else if (value(a, L"/D=", dirArg) || value(a, L"/LANG=", langArg) || value(a, L"/SUBTITLES=", subtitlesArg)) {}
        else if (value(a, L"/SCALE=", v)) scale = _wtoi(v.c_str());   // to look at the window in another scale
    }
    LocalFree(argv);
    const bool hasPackage = openPackage(g.pkg);
    const bool uninstalling = uninstallMode || (!hasPackage && fs::exists(fs::path(selfPath()).parent_path() / kManifest));
    g.opt.langChosen = langFromCode(langArg, g_lang);
    if (!g.opt.langChosen) g_lang = startLanguage(uninstalling);

    int code = 0;
    if (uninstalling) {
        code = uninstall(silent);
    } else if (!hasPackage) {
        if (!silent) ask(nullptr, Txt::windowTitle, Txt::badPayload, TD_ERROR_ICON, {Txt::ok});
        code = 1;
    } else if (silent) {
        Options& opt = g.opt;
        opt.dir = dirArg.empty() ? defaultInstallDir() : dirArg;
        opt.launch = false;
        opt.desktop = GetFileAttributesW(desktopLink().c_str()) != INVALID_FILE_ATTRIBUTES;
        opt.subtitles = !subtitlesArg.empty() ? _wcsicmp(subtitlesArg.c_str(), L"yes") == 0
                                              : fs::exists(subtitles::packDir(opt.dir));
        std::wstring error;
        if (appRunning(opt.dir)) {
            error = tr(Txt::running);
            code = 1;
        } else if (!install(g.pkg, opt, Progress{}, error)) {
            code = 1;
        } else if (opt.subtitles && !installSubtitles(opt.dir, Progress{}, error)) {
            code = kExitNoSubtitles;
        }
        if (code != 0 && !error.empty()) {
            // Silent runs have no window: leave the reason where support can read it.
            std::wstring path = knownFolder(FOLDERID_LocalAppData) + L"\\DFiptvPlayer-setup-error.txt";
            std::ofstream out(path, std::ios::binary | std::ios::trunc);
            out << toUtf8(error) << "\r\n";
        }
    } else {
        if (!subtitlesArg.empty()) g.opt.subtitles = _wcsicmp(subtitlesArg.c_str(), L"no") != 0;
        code = runWizard(inst, scale);
    }
    CoUninitialize();
    return code;
}
