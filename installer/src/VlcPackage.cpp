#include "VlcPackage.h"
#include "Watchdog.h"
#include "core/RunHidden.h"
#include "core/Sha256.h"

#include <windows.h>
#include <winhttp.h>

#include <fstream>
#include <vector>

#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "version.lib")

namespace dfiptv::vlcpkg {
namespace fs = std::filesystem;
namespace {

struct Handle {
    HINTERNET h = nullptr;
    Handle(HINTERNET x) : h(x) {}
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    ~Handle() { if (h) WinHttpCloseHandle(h); }
};

#ifdef DFIPTV_SETUP_TEST   // servidor local: "porta/caminho"
const wchar_t* const kTestUrl = _wgetenv(L"DFIPTV_TEST_VLC_URL");
const double kStall = 6;
#else
constexpr const wchar_t* kTestUrl = nullptr;
constexpr double kStall = setup::kStallSeconds;
#endif

// GET sem redirecionamento. `sink` recebe cada bloco; o que não for Ok interrompe.
Result get(std::wstring path, int& status, uint64_t& total, const std::atomic<bool>& cancel,
           const std::function<void(int, int)>& idle,
           const std::function<Result(const char*, DWORD)>& sink) {
    status = 0;
    total  = 0;
    Handle session(WinHttpOpen(L"DFiptvPlayer/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                               WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session.h) return Result::Network;
    WinHttpSetTimeouts(session.h, 15000, 15000, 30000, 30000);
    INTERNET_PORT port = INTERNET_DEFAULT_HTTPS_PORT;
    if (kTestUrl) {
        port = static_cast<INTERNET_PORT>(_wtoi(kTestUrl));
        path = wcschr(kTestUrl, L'/');
    }
    Handle conn(WinHttpConnect(session.h, kTestUrl ? L"127.0.0.1" : kHost, port, 0));
    if (!conn.h) return Result::Network;
    const HINTERNET req = WinHttpOpenRequest(conn.h, L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER,
                                  WINHTTP_DEFAULT_ACCEPT_TYPES, kTestUrl ? 0 : WINHTTP_FLAG_SECURE);
    if (!req) return Result::Network;
    setup::Watchdog dog(cancel, kStall, idle);   // dono de `req`; morre antes de `conn`
    dog.setRequest(req);
    DWORD off = WINHTTP_DISABLE_REDIRECTS;
    WinHttpSetOption(req, WINHTTP_OPTION_DISABLE_FEATURE, &off, sizeof off);
    if (!WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, nullptr, 0, 0, 0) ||
        !WinHttpReceiveResponse(req, nullptr))
        return cancel ? Result::Cancelled : Result::Network;   // inclui certificado inválido
    dog.touch();
    DWORD code = 0, sz = sizeof code;
    WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                        &code, &sz, WINHTTP_NO_HEADER_INDEX);
    status = static_cast<int>(code);
    if (code != 200) return Result::HttpStatus;
    DWORD length = 0;
    sz = sizeof length;
    if (WinHttpQueryHeaders(req, WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &length, &sz, WINHTTP_NO_HEADER_INDEX))
        total = length;

    std::vector<char> buf(64 * 1024);
    uint64_t got = 0;
    for (;;) {
        DWORD read = 0;
        if (!WinHttpReadData(req, buf.data(), static_cast<DWORD>(buf.size()), &read)) return cancel ? Result::Cancelled : Result::Incomplete;
        dog.touch();
        if (read == 0) break;
        got += read;
        if (const Result r = sink(buf.data(), read); r != Result::Ok) return r;
        dog.touch();   // o disco lento não conta como conexão parada
    }
    return total != 0 && got != total ? Result::Incomplete : Result::Ok;
}

} // namespace

Version parseVersion(const std::string& text) {
    Version v;
    int part = 0, digits = 0;
    for (char c : text) {
        if (c >= '0' && c <= '9') {
            if (++digits > 4) return {};
            v.part[part] = v.part[part] * 10 + (c - '0');
        } else if (c == '.' && digits > 0 && part < 3) {
            ++part;
            digits = 0;
        } else {
            return {};
        }
    }
    return digits > 0 && part >= 2 ? v : Version{};
}

Version fileVersion(const fs::path& file) {
    Version v;
    DWORD ignored = 0;
    const DWORD size = GetFileVersionInfoSizeW(file.c_str(), &ignored);
    if (!size) return v;
    std::vector<char> data(size);
    VS_FIXEDFILEINFO* info = nullptr;
    UINT len = 0;
    if (!GetFileVersionInfoW(file.c_str(), 0, size, data.data()) ||
        !VerQueryValueW(data.data(), L"\\", reinterpret_cast<void**>(&info), &len) || !info)
        return v;
    v.part[0] = HIWORD(info->dwFileVersionMS);
    v.part[1] = LOWORD(info->dwFileVersionMS);
    v.part[2] = HIWORD(info->dwFileVersionLS);
    v.part[3] = LOWORD(info->dwFileVersionLS);
    return v;
}

std::wstring zipName(const std::string& version) {
    return L"vlc-" + std::wstring(version.begin(), version.end()) + L"-win64.zip";
}

std::wstring zipUrlPath(const std::string& version) {
    return kRoot + std::wstring(version.begin(), version.end()) + L"/win64/" + zipName(version);
}

Result download(const std::wstring& urlPath, const fs::path& out, const std::string& sha256,
                const std::function<void(uint64_t, uint64_t)>& progress, const std::function<void(int, int)>& idle,
                const std::atomic<bool>* cancel, int& httpStatus) {
#ifdef DFIPTV_SETUP_TEST
    if (_wgetenv(L"DFIPTV_TEST_OFFLINE")) return Result::Network;
    if (const wchar_t* local = _wgetenv(L"DFIPTV_TEST_VLC_ZIP")) {
        std::error_code copied;
        return std::filesystem::copy_file(local, out, copied) ? Result::Ok : Result::Disk;
    }
#endif
    std::error_code ec;
    std::ofstream f(out, std::ios::binary | std::ios::trunc);
    Sha256 sha;
    if (!f || !sha.open()) return Result::Disk;
    static const std::atomic<bool> never{false};
    uint64_t got = 0, total = 0;
    Result r = get(urlPath, httpStatus, total, cancel ? *cancel : never, idle, [&](const char* p, DWORD n) {
        if (cancel && cancel->load()) return Result::Cancelled;
        if (!f.write(p, n) || !sha.update(p, n)) return Result::Disk;
        got += n;
        if (got > 500ull * 1024 * 1024) return Result::BadHash;   // grande demais para ser o pacote
        if (progress) progress(got, total);
        return Result::Ok;
    });
    f.close();
    if (r == Result::Ok && !f) r = Result::Disk;
    if (r == Result::Ok && sha.finish() != sha256) r = Result::BadHash;
    if (r != Result::Ok) fs::remove(out, ec);
    return r;
}

bool extractZip(const fs::path& zip, const fs::path& dest, const std::string& version) {
    wchar_t sys[MAX_PATH]{};
    GetSystemDirectoryW(sys, MAX_PATH);
    std::wstring members;
    for (const wchar_t* m : {L"libvlc.dll", L"libvlccore.dll", L"vlc-cache-gen.exe", L"plugins"})
        members += L"vlc-" + std::wstring(version.begin(), version.end()) + L"/" + m + L" ";
    // Só nomes: o tar.exe não abre caminhos com letras fora da página de código do Windows.
    return runHidden(fs::path(sys) / L"tar.exe",
                     L"-xf \"" + zip.filename().wstring() + L"\" -C \"" + dest.filename().wstring() + L"\" " + members, 5 * 60 * 1000,
                     zip.parent_path()) == 0;
}

} // namespace dfiptv::vlcpkg
