#include "VlcRuntime.h"
#include "VlcPlugins.h"

#include <windows.h>
#include <winhttp.h>
#include <bcrypt.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <thread>
#include <vector>

#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "bcrypt.lib")

namespace dfiptv::setup {
namespace fs = std::filesystem;
namespace {

constexpr int kAttempts = 3;
const wchar_t* kTopDir  = L"vlc-3.0.21";   // pasta de topo dentro do zip

// SHA256 incremental pelo CNG (bcrypt.dll, presente em todo Windows).
class Sha256 {
public:
    bool open() {
        if (BCryptOpenAlgorithmProvider(&m_alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) return false;
        DWORD len = 0, cb = 0;
        BCryptGetProperty(m_alg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&len), sizeof len, &cb, 0);
        m_obj.resize(len);
        return BCryptCreateHash(m_alg, &m_hash, m_obj.data(), len, nullptr, 0, 0) == 0;
    }
    void update(const void* p, size_t n) {
        BCryptHashData(m_hash, static_cast<PUCHAR>(const_cast<void*>(p)), static_cast<ULONG>(n), 0);
    }
    std::string finish() {
        unsigned char d[32]{};
        BCryptFinishHash(m_hash, d, sizeof d, 0);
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
    std::vector<UCHAR> m_obj;
};

std::wstring mb(unsigned long long bytes) {
    wchar_t b[32];
    std::swprintf(b, 32, L"%.1f MB", static_cast<double>(bytes) / 1048576.0);
    return b;
}

// Uma tentativa de download. Retorna true com o SHA256 em `hexOut`.
// `cancelled` é true quando o usuário cancelou (não se repete).
bool downloadOnce(const fs::path& out, bool pt, std::string& hexOut,
                  const std::function<void(double, const std::wstring&)>& report,
                  std::atomic<bool>* cancel, bool& cancelled, std::wstring& err) {
    cancelled = false;
    HINTERNET session = WinHttpOpen(L"DFiptvPlayer-Setup/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) { err = pt ? L"sem acesso à rede (WinHTTP)" : L"no network access (WinHTTP)"; return false; }
    WinHttpSetTimeouts(session, 15000, 15000, 30000, 60000);

    HINTERNET conn = WinHttpConnect(session, kVlcHost, INTERNET_DEFAULT_HTTPS_PORT, 0);
    HINTERNET req  = conn ? WinHttpOpenRequest(conn, L"GET", kVlcPath, nullptr, WINHTTP_NO_REFERER,
                                               WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)
                          : nullptr;
    bool ok = false;
    unsigned long long total = 0, got = 0;
    std::ofstream f;
    Sha256 sha;

    auto netError = [&](const wchar_t* pt_msg, const wchar_t* en_msg) {
        err = pt ? pt_msg : en_msg;
    };

    if (!req) {
        netError(L"não foi possível conectar a get.videolan.org",
                 L"could not connect to get.videolan.org");
        goto done;
    }
    if (!WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, nullptr, 0, 0, 0) ||
        !WinHttpReceiveResponse(req, nullptr)) {
        netError(L"falha na conexão com get.videolan.org",
                 L"connection to get.videolan.org failed");
        goto done;
    }
    {
        DWORD status = 0, sz = sizeof status;
        WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz, WINHTTP_NO_HEADER_INDEX);
        if (status != 200) {
            err = (pt ? L"o servidor respondeu HTTP " : L"server answered HTTP ") + std::to_wstring(status);
            goto done;
        }
        DWORD cl = 0;
        sz = sizeof cl;
        if (WinHttpQueryHeaders(req, WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER,
                                WINHTTP_HEADER_NAME_BY_INDEX, &cl, &sz, WINHTTP_NO_HEADER_INDEX))
            total = cl;
        if (total == 0) total = kVlcSizeHint;
    }

    f.open(out, std::ios::binary | std::ios::trunc);
    if (!f || !sha.open()) {
        err = pt ? L"não foi possível gravar o arquivo temporário" : L"cannot write the temporary file";
        goto done;
    }
    {
        std::vector<char> buf(64 * 1024);
        for (;;) {
            if (cancel && cancel->load()) { cancelled = true; goto done; }
            DWORD avail = 0;
            if (!WinHttpQueryDataAvailable(req, &avail)) {
                netError(L"a conexão caiu durante o download", L"the connection dropped during download");
                goto done;
            }
            if (avail == 0) break;
            DWORD want = avail < buf.size() ? avail : static_cast<DWORD>(buf.size());
            DWORD read = 0;
            if (!WinHttpReadData(req, buf.data(), want, &read)) {
                netError(L"a conexão caiu durante o download", L"the connection dropped during download");
                goto done;
            }
            if (read == 0) break;
            f.write(buf.data(), read);
            sha.update(buf.data(), read);
            got += read;
            if (report) {
                const double frac = static_cast<double>(got) / static_cast<double>(total);
                std::wstring text = (pt ? L"Baixando o motor de vídeo (libVLC " : L"Downloading the video engine (libVLC ") +
                                    std::wstring(kVlcVersion) + L"): " + mb(got) + L" / " + mb(total);
                report(frac > 1.0 ? 1.0 : frac, text);
            }
        }
    }
    f.close();
    if (!f && got == 0) { err = pt ? L"erro ao gravar o download" : L"error writing the download"; goto done; }
    if (got == 0 || got != total) {
        // Content-Length conhecido e diferente: download incompleto.
        err = pt ? L"download incompleto do libVLC" : L"incomplete libVLC download";
        goto done;
    }
    hexOut = sha.finish();
    ok = true;

done:
    if (req) WinHttpCloseHandle(req);
    if (conn) WinHttpCloseHandle(conn);
    if (session) WinHttpCloseHandle(session);
    if (f.is_open()) f.close();
    return ok;
}

// Executa tar.exe (do sistema) e espera até 5 minutos.
bool extractZip(const fs::path& zip, const fs::path& dest) {
    wchar_t sys[MAX_PATH]{};
    GetSystemDirectoryW(sys, MAX_PATH);
    std::wstring cmd = std::wstring(L"\"") + sys + L"\\tar.exe\" -xf \"" + zip.wstring() +
                       L"\" -C \"" + dest.wstring() + L"\"";
    STARTUPINFOW si{sizeof(si)};
    si.dwFlags     = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                        nullptr, &si, &pi))
        return false;
    const DWORD wait = WaitForSingleObject(pi.hProcess, 5 * 60 * 1000);
    DWORD code = 1;
    if (wait == WAIT_OBJECT_0) GetExitCodeProcess(pi.hProcess, &code);
    else TerminateProcess(pi.hProcess, 1);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return wait == WAIT_OBJECT_0 && code == 0;
}

// Pasta temporária única para o download e a extração.
fs::path makeTempDir() {
    const auto tick = std::chrono::steady_clock::now().time_since_epoch().count();
    fs::path p = fs::temp_directory_path() / (L"DFiptvSetup-" + std::to_wstring(GetCurrentProcessId()) +
                                             L"-" + std::to_wstring(tick % 1000000007));
    std::error_code ec;
    fs::create_directories(p, ec);
    return p;
}

} // namespace

bool installVlcRuntime(const std::wstring& dir, bool pt,
                       const std::function<void(double, const std::wstring&)>& report,
                       std::atomic<bool>* cancel,
                       std::vector<std::wstring>& installed,
                       std::wstring& error) {
    const fs::path tmp = makeTempDir();
    const fs::path zip = tmp / L"vlc.zip";
    const fs::path ext = tmp / L"extract";
    std::error_code ec;
    auto cleanup = [&]() { fs::remove_all(tmp, ec); };

    // 1) Download com novas tentativas.
    std::string hex;
    bool downloaded = false;
    for (int attempt = 1; attempt <= kAttempts && !downloaded; ++attempt) {
        bool cancelled = false;
        std::wstring err;
        if (attempt > 1) {
            if (report) report(0.0, pt ? L"Nova tentativa de download..." : L"Retrying the download...");
            for (int ms = 0; ms < (attempt == 2 ? 2000 : 5000); ms += 100) {
                if (cancel && cancel->load()) { cleanup(); error.clear(); return false; }
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
        }
        downloaded = downloadOnce(zip, pt, hex, report, cancel, cancelled, err);
        if (cancelled) { cleanup(); error.clear(); return false; }
        if (!downloaded && attempt == kAttempts) {
            error = (pt ? L"Não foi possível baixar o libVLC (" : L"Could not download libVLC (") + err +
                    (pt ? L"). Verifique a conexão e execute o instalador de novo."
                        : L"). Check your connection and run the installer again.");
            cleanup();
            return false;
        }
    }

    // 2) Confere o SHA256 publicado pela VideoLAN.
    if (hex != kVlcSha256) {
        error = pt ? L"O arquivo baixado do libVLC não confere com o SHA256 esperado. Nada foi instalado; tente de novo mais tarde."
                   : L"The downloaded libVLC file does not match the expected SHA256. Nothing was installed; try again later.";
        cleanup();
        return false;
    }

    // 3) Extrai.
    if (report) report(1.0, pt ? L"Extraindo o motor de vídeo..." : L"Extracting the video engine...");
    fs::create_directories(ext, ec);
    if (!extractZip(zip, ext)) {
        error = pt ? L"Falha ao extrair o libVLC (tar.exe)." : L"Failed to extract libVLC (tar.exe).";
        cleanup();
        return false;
    }

    // 4) Copia o necessário para a pasta de instalação.
    const fs::path src = ext / kTopDir;
    const fs::path dst = dir;
    auto copyOne = [&](const fs::path& rel) -> bool {
        fs::create_directories((dst / rel).parent_path(), ec);
        fs::copy_file(src / rel, dst / rel, fs::copy_options::overwrite_existing, ec);
        if (ec) {
            error = (pt ? L"Não foi possível copiar " : L"Could not copy ") + rel.wstring();
            return false;
        }
        installed.push_back(rel.wstring());
        return true;
    };
    for (const wchar_t* f : {L"libvlc.dll", L"libvlccore.dll", L"vlc-cache-gen.exe"})
        if (!copyOne(f)) { cleanup(); return false; }

    // Only the whitelisted plugins (vlc/plugins.txt, generated into VlcPlugins.h).
    for (const char* utf8 : kVlcPlugins) {
        const std::wstring rel(utf8, utf8 + std::strlen(utf8));   // ASCII paths
        if (!copyOne(fs::path(L"plugins") / fs::path(rel).make_preferred())) { cleanup(); return false; }
    }

    cleanup();
    return true;
}

} // namespace dfiptv::setup
