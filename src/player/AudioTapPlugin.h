#pragma once
// Contrato entre AudioTap.cpp (app) e AudioTapPlugin.cpp (DLL).
#include <cstdint>

// Roda na thread de som do VLC. `stream` muda a cada abertura do som; `pts` e quando a
// primeira amostra e ouvida, em us no relogio do VLC.
using TapCallback = void (*)(const void* player, unsigned stream, const float* samples, unsigned frames,
                             unsigned channels, unsigned rate, int64_t pts);
using TapAttachFn = void (*)(void* player);
using TapListenFn = void (*)(const void* player, TapCallback callback);
