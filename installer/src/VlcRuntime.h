#pragma once
// Baixa o libVLC oficial durante a instalação (não vai dentro do setup).
//
//   1. baixa https://get.videolan.org/vlc/3.0.21/win64/vlc-3.0.21-win64.zip
//      (WinHTTP, com progresso, 3 tentativas e cancelamento);
//   2. confere o SHA256 fixo abaixo (o publicado pela VideoLAN);
//   3. extrai com tar.exe (já vem no Windows 10 1803+) numa pasta temporária;
//   4. copia libvlc.dll, libvlccore.dll, vlc-cache-gen.exe e plugins\ para a
//      pasta de instalação e devolve a lista de arquivos copiados.
//
// O plugins.dat é gerado depois, por setup.cpp, com vlc-cache-gen.exe.

#include <atomic>
#include <functional>
#include <string>
#include <vector>

namespace dfiptv::setup {

// Versão e hash do pacote oficial. Para atualizar o libVLC, troque os três
// valores juntos (URL, SHA256 do arquivo .sha256 publicado ao lado do zip).
inline constexpr const wchar_t* kVlcVersion = L"3.0.21";
inline constexpr const wchar_t* kVlcHost    = L"get.videolan.org";
inline constexpr const wchar_t* kVlcPath    = L"/vlc/3.0.21/win64/vlc-3.0.21-win64.zip";
inline constexpr const char*    kVlcSha256  = "a0b7ec02b50adf6417eed014fb8df50af39690505a4225b85b3dc2ed17d14843";
inline constexpr unsigned long long kVlcSizeHint = 77665682ull;   // só para a barra, se faltar Content-Length

// `pt`: mensagens em português. `installed` recebe os caminhos relativos à
// pasta de instalação (para o rollback e o manifesto do desinstalador).
// Retorna false com `error` preenchido em falha. Cancelamento: error vazio.
bool installVlcRuntime(const std::wstring& dir, bool pt,
                       const std::function<void(double, const std::wstring&)>& report,
                       std::atomic<bool>* cancel,
                       std::vector<std::wstring>& installed,
                       std::wstring& error);

} // namespace dfiptv::setup
