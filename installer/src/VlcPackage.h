#pragma once
// Pacote oficial da libVLC: baixar, conferir e extrair. Só o instalador usa.
// Não devolve textos: quem chama traduz o Result.

#include <atomic>
#include <climits>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>

namespace dfiptv::vlcpkg {

// Servidor fixo. Não use get.videolan.org: ele redireciona para espelhos
// http://. Redirecionamentos são recusados.
inline constexpr const wchar_t* kHost = L"download.videolan.org";
inline constexpr const wchar_t* kRoot = L"/pub/videolan/vlc/";

enum class Result { Ok, Cancelled, Network, HttpStatus, Incomplete, Disk, BadHash, Extract };

struct Version {
    int  part[4] = {0, 0, 0, 0};
    bool valid() const { return part[0] > 0; }
    auto operator<=>(const Version&) const = default;
};
Version      parseVersion(const std::string& text);   // "3.0.24" ou "3.0.7.1"; inválida se houver outra coisa
// Versão gravada no recurso do arquivo (libvlc.dll). Inválida se não der para ler.
Version      fileVersion(const std::filesystem::path& file);

std::wstring zipName(const std::string& version);     // vlc-3.0.24-win64.zip
std::wstring zipUrlPath(const std::string& version);  // /pub/videolan/vlc/3.0.24/win64/vlc-3.0.24-win64.zip

// Baixa para `out` e confere o SHA256 (hex minúsculo). Se não bater, apaga o
// arquivo e devolve BadHash. `progress(recebido, total)`.
Result download(const std::wstring& urlPath, const std::filesystem::path& out, const std::string& sha256,
                const std::function<void(uint64_t, uint64_t)>& progress, const std::atomic<bool>* cancel,
                int& httpStatus);

// Extrai só as DLLs e os plugins (sem traduções e temas), com o tar.exe do
// Windows (10 1803+). `dest` precisa existir; tudo cai em dest\vlc-<versão>.
bool extractZip(const std::filesystem::path& zip, const std::filesystem::path& dest, const std::string& version);

// Roda um programa escondido e espera. O processo morre junto com este.
// Devolve o código de saída, ou kNotFinished se não abriu ou passou do tempo.
inline constexpr int kNotFinished = INT_MIN;
int runHidden(const std::filesystem::path& exe, const std::wstring& args, unsigned timeoutMs);

} // namespace dfiptv::vlcpkg
