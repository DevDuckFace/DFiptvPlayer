#pragma once
// Corrige em memoria um defeito do libVLC 3.0.24 que multiplica o uso de CPU com varios
// canais (ver "Espera das threads do VLC" no ARQUITETURA.md). O arquivo da DLL nao muda.

struct HINSTANCE__;

namespace dfiptv::player {

// Argumento de linha de comando que deixa o VLC como veio, para diagnostico.
inline constexpr const wchar_t* kOriginalWaitsArg = L"--vlc-original-waits";

// Chamar uma vez com a libvlccore.dll recem-carregada, antes de libvlc.dll e de qualquer
// instancia do libVLC: uma thread que ja esperasse do jeito antigo ficaria presa.
// So age na 3.0.24 oficial e se tudo conferir; senao nada muda. Escreve uma linha no log.
bool useNativeVlcWaits(HINSTANCE__* libvlccore);

} // namespace dfiptv::player
