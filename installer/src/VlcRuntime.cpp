#include "VlcRuntime.h"
#include "Texts.h"
#include "VlcPlugins.h"
#include "VlcVersion.h"
#include "VlcPackage.h"

#include <windows.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <set>
#include <thread>

namespace dfiptv::setup {
namespace fs = std::filesystem;
using vlcpkg::Result;
namespace {

constexpr int kAttempts = 3;
// libvlc.dll é copiada por último: a versão dela diz se a cópia terminou.
const wchar_t* const kCoreFiles[] = {L"vlc-cache-gen.exe", L"libvlccore.dll", L"libvlc.dll"};

std::wstring wide(const char* ascii) { return std::wstring(ascii, ascii + std::strlen(ascii)); }

fs::path pluginPath(const char* p) { return fs::path(L"plugins") / fs::path(wide(p)).make_preferred(); }

std::wstring describe(Result r, int http) {
    switch (r) {
        case Result::HttpStatus: return tr(Txt::errServer, {std::to_wstring(http)});
        case Result::Incomplete: return tr(Txt::errInterrupted);
        case Result::Disk:       return tr(Txt::errDisk);
        case Result::BadHash:    return tr(Txt::errCorrupt);
        default:                 return tr(Txt::errNoConnection, {vlcpkg::kHost});
    }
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

bool vlcRuntimeCurrent(const std::wstring& dir) {
    std::error_code ec;
    auto present = [&](const fs::path& rel) {
        const fs::path p = fs::path(dir) / rel;
        return fs::is_regular_file(p, ec) && fs::file_size(p, ec) > 0;
    };
    for (const wchar_t* f : kCoreFiles)
        if (!present(f)) return false;
    for (const auto& p : kVlcPlugins)
        if (!p.optional && !present(pluginPath(p.path))) return false;
    // Exatamente esta versão, nem mais nova: o app depende dela (ver ARQUITETURA.md).
    const vlcpkg::Version want = vlcpkg::parseVersion(kVlcVersion);
    return vlcpkg::fileVersion(fs::path(dir) / L"libvlc.dll") == want &&
           vlcpkg::fileVersion(fs::path(dir) / L"libvlccore.dll") == want;
}

bool installVlcRuntime(const std::wstring& dir,
                       const std::function<void(double, const std::wstring&)>& report,
                       std::atomic<bool>* cancel,
                       std::vector<std::wstring>& installed,
                       std::wstring& error) {
    const fs::path tmp = makeTempDir();
    const fs::path zip = tmp / L"vlc.zip";
    const fs::path ext = tmp / L"extract";
    std::error_code ec;
    auto cleanup = [&]() { fs::remove_all(tmp, ec); };
    error.clear();

    // 1) Download com SHA256 conferido e novas tentativas.
    Result r = Result::Network;
    int http = 0;
    std::atomic<double> fraction{0};
    for (int attempt = 1; attempt <= kAttempts; ++attempt) {
        if (attempt > 1) {
            if (report) report(0.0, tr(Txt::vlcRetry));
            for (int ms = 0; ms < (attempt == 2 ? 2000 : 5000); ms += 100) {
                if (cancel && cancel->load()) { cleanup(); return false; }
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
        }
        http = 0;
        r = vlcpkg::download(vlcpkg::zipUrlPath(kVlcVersion), zip, kVlcSha256,
            [&](uint64_t got, uint64_t total) {
                if (!report) return;
                if (!total) total = kVlcSize;
                fraction = got > total ? 1.0 : static_cast<double>(got) / static_cast<double>(total);
                report(fraction,
                       tr(Txt::vlcDownload, {sizeText(got), sizeText(total)}));
            }, [&](int quiet, int left) {
                if (report) report(fraction, tr(Txt::noData, {std::to_wstring(quiet), std::to_wstring(left)}));
            }, cancel, http);
        if (r == Result::Ok) break;
        if (r == Result::Cancelled) { cleanup(); return false; }
    }
    if (r != Result::Ok) {   // só aqui: cancelar numa nova tentativa não é falha
        error = describe(r, http);
        cleanup();
        return false;
    }

    // 2) Extrai.
    if (report) report(1.0, tr(Txt::vlcExtract));
    fs::create_directories(ext, ec);
    if (!vlcpkg::extractZip(zip, ext, kVlcVersion)) {
        error = tr(Txt::vlcExtractFailed);
        cleanup();
        return false;
    }

    // 3) Copia só o necessário para a pasta de instalação.
    const fs::path src = ext / (L"vlc-" + wide(kVlcVersion));
    auto copyOne = [&](const fs::path& rel) -> bool {
        const fs::path to = fs::path(dir) / rel;
        fs::create_directories(to.parent_path(), ec);
        fs::copy_file(src / rel, to, fs::copy_options::overwrite_existing, ec);
        if (ec) {
            error = tr(Txt::cannotWrite, {rel.wstring()});
            return false;
        }
        installed.push_back(rel.wstring());
        return true;
    };
    std::set<fs::path> fresh;
    for (const auto& p : kVlcPlugins) {   // vlc/plugins.txt
        const fs::path rel = pluginPath(p.path);
        if (p.optional && !fs::exists(src / rel, ec)) continue;
        if (!copyOne(rel)) { cleanup(); return false; }
        fresh.insert(rel);
    }
    for (const wchar_t* f : kCoreFiles)
        if (!copyOne(f)) { cleanup(); return false; }

    // Plugins da versão anterior que esta não traz: não misturar as duas.
    std::vector<fs::path> stale;
    for (const auto& e : fs::recursive_directory_iterator(fs::path(dir) / L"plugins", ec))
        if (e.path().extension() == L".dll" && !fresh.count(e.path().lexically_relative(dir))) stale.push_back(e.path());
    for (const auto& p : stale) fs::remove(p, ec);
    cleanup();
    return true;
}

} // namespace dfiptv::setup
