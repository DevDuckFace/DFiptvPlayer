#pragma once
// Baixa a libVLC oficial durante a instalação (não vai dentro do setup).
//
//   1. baixa o zip oficial de download.videolan.org (HTTPS, 3 tentativas);
//   2. confere o SHA256 fixo gerado pelo CMake (VlcVersion.h);
//   3. extrai com tar.exe (já vem no Windows 10 1803+) numa pasta temporária;
//   4. copia as DLLs e os plugins da lista branca para a pasta de instalação.
//
// O download e a extração ficam em VlcPackage.
// O plugins.dat é gerado depois, por setup.cpp, com vlc-cache-gen.exe.

#include <atomic>
#include <functional>
#include <string>
#include <vector>

namespace dfiptv::setup {

// true se a libVLC em `dir` tem exatamente a versão deste instalador e
// todos os arquivos necessários. Senão o setup chama installVlcRuntime.
bool vlcRuntimeCurrent(const std::wstring& dir);

// `pt`: mensagens em português. `installed` recebe os caminhos relativos à
// pasta de instalação (para o rollback e o manifesto do desinstalador).
// Retorna false com `error` preenchido em falha. Cancelamento: error vazio.
bool installVlcRuntime(const std::wstring& dir, bool pt,
                       const std::function<void(double, const std::wstring&)>& report,
                       std::atomic<bool>* cancel,
                       std::vector<std::wstring>& installed,
                       std::wstring& error);

} // namespace dfiptv::setup
