#pragma once
// Carrega a libVLC da pasta do exe, por caminho completo. Chame uma vez no começo
// do main, antes de qualquer função libvlc_* (o exe a liga com delay-load).
// false se faltar uma das DLLs.

namespace dfiptv {

bool loadVlc();

} // namespace dfiptv
