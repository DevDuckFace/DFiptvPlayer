#include "VlcPackage.h"

#include <windows.h>
#include <bcrypt.h>
#include <winhttp.h>

#include <cstdio>
#include <fstream>
#include <vector>

#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "version.lib")

namespace dfiptv::vlcpkg {
namespace fs = std::filesystem;
namespace {

class Sha256 {
public:
    bool open() {
        if (BCryptOpenAlgorithmProvider(&m_alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) return false;
        return BCryptCreateHash(m_alg, &m_hash, nullptr, 0, nullptr, 0, 0) == 0;
    }
    bool update(const void* p, size_t n) {
        return BCryptHashData(m_hash, static_cast<PUCHAR>(const_cast<void*>(p)), static_cast<ULONG>(n), 0) == 0;
    }
    std::string finish() {
        unsigned char d[32]{};
        if (BCryptFinishHash(m_hash, d, sizeof d, 0) != 0) return {};
        std::string hex;
        char b[3];
        for (unsigned char c : d) { std::snprintf(b, sizeof b, "%02x", c); hex += b; }
        return hex;
    }
    ~Sha256() {
        if (m_hash) BCryptDestroyHash(m_hash);
        if (m_alg) BCryptCloseAlgorithmProvider(m_alg, 0);
    }
private:
    BCRYPT_ALG_HANDLE  m_alg  = nullptr;
    BCRYPT_HASH_HANDLE m_hash = nullptr;
};

struct Handle {
    HINTERNET h = nullptr;
    Handle(HINTERNET x) : h(x) {}
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    ~Handle() { if (h) WinHttpCloseHandle(h); }
};

// GET sem redirecionamento. `sink` recebe cada bloco; false interrompe.
Result get(const std::wstring& path, int& status, uint64_t& total,
           const std::function<Result(const char*, DWORD)>& sink) {
    status = 0;
    total  = 0;
    Handle session(WinHttpOpen(L"DFiptvPlayer/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                               WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session.h) return Result::Network;
    WinHttpSetTimeouts(session.h, 15000, 15000, 30000, 30000);
    Handle conn(WinHttpConnect(session.h, kHost, INTERNET_DEFAULT_HTTPS_PORT, 0));
    if (!conn.h) return Result::Network;
    Handle req(WinHttpOpenRequest(conn.h, L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER,
                                  WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE));
    if (!req.h) return Result::Network;
    DWORD off = WINHTTP_DISABLE_REDIRECTS;
    WinHttpSetOption(req.h, WINHTTP_OPTION_DISABLE_FEATURE, &off, sizeof off);
    if (!WinHttpSendRequest(req.h, WINHTTP_NO_ADDITIONAL_HEADERS, 0, nullptr, 0, 0, 0) ||
        !WinHttpReceiveResponse(req.h, nullptr))
        return Result::Network;   // inclui certificado inválido
    DWORD code = 0, sz = sizeof code;
    WinHttpQueryHeaders(req.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                        &code, &sz, WINHTTP_NO_HEADER_INDEX);
    status = static_cast<int>(code);
    if (code != 200) return Result::HttpStatus;
    DWORD length = 0;
    sz = sizeof length;
    if (WinHttpQueryHeaders(req.h, WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &length, &sz, WINHTTP_NO_HEADER_INDEX))
        total = length;

    std::vector<char> buf(64 * 1024);
    uint64_t got = 0;
    for (;;) {
        DWORD read = 0;
        if (!WinHttpReadData(req.h, buf.data(), static_cast<DWORD>(buf.size()), &read)) return Result::Incomplete;
        if (read == 0) break;
        got += read;
        if (const Result r = sink(buf.data(), read); r != Result::Ok) return r;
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
                const std::function<void(uint64_t, uint64_t)>& progress, const std::atomic<bool>* cancel,
                int& httpStatus) {
    std::error_code ec;
    std::ofstream f(out, std::ios::binary | std::ios::trunc);
    Sha256 sha;
    if (!f || !sha.open()) return Result::Disk;
    uint64_t got = 0, total = 0;
    Result r = get(urlPath, httpStatus, total, [&](const char* p, DWORD n) {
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

int runHidden(const fs::path& exe, const std::wstring& args, unsigned timeoutMs) {
    std::wstring cmd = L"\"" + exe.wstring() + L"\" " + args;
    STARTUPINFOW si{sizeof(si)};
    si.dwFlags     = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr,
                        exe.parent_path().c_str(), &si, &pi))
        return kNotFinished;
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof limits);
    AssignProcessToJobObject(job, pi.hProcess);
    ResumeThread(pi.hThread);
    int result = kNotFinished;
    if (WaitForSingleObject(pi.hProcess, timeoutMs) == WAIT_OBJECT_0) {
        DWORD code = 1;
        GetExitCodeProcess(pi.hProcess, &code);
        result = static_cast<int>(code);
    } else {
        TerminateProcess(pi.hProcess, 1);
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (job) CloseHandle(job);
    return result;
}

bool extractZip(const fs::path& zip, const fs::path& dest, const std::string& version) {
    wchar_t sys[MAX_PATH]{};
    GetSystemDirectoryW(sys, MAX_PATH);
    std::wstring members;
    for (const wchar_t* m : {L"libvlc.dll", L"libvlccore.dll", L"vlc-cache-gen.exe", L"plugins"})
        members += L"vlc-" + std::wstring(version.begin(), version.end()) + L"/" + m + L" ";
    return runHidden(fs::path(sys) / L"tar.exe",
                     L"-xf \"" + zip.wstring() + L"\" -C \"" + dest.wstring() + L"\" " + members, 5 * 60 * 1000) == 0;
}

} // namespace dfiptv::vlcpkg
