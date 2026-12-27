// SPDX-License-Identifier: LGPL-2.1-or-later   (como a libVLC, cujos cabecalhos entram aqui)
//
// Plugin da libVLC 3: entrega ao app o audio decodificado de um player, antes do volume e
// do mudo, e repassa cada bloco sem mexer. E a libdfiptv_tap_plugin.dll, em
// plugins/audio_filter, compilada separada do app; quem fala com ela e AudioTap.cpp.
#include <winsock2.h>
#include <windows.h>
#include <BaseTsd.h>

// Os cabecalhos do SDK contam com estes dois, que o MSVC nao tem.
typedef SSIZE_T ssize_t;
static inline int poll(struct pollfd* fds, unsigned count, int timeout) { return WSAPoll(fds, count, timeout); }

#define MODULE_STRING "dfiptv_tap"
#define MODULE_NAME dfiptv_tap
#define __PLUGIN__ 1
#include <vlc_common.h>
#include <vlc_plugin.h>
#include <vlc_aout.h>
#include <vlc_block.h>
#include <vlc_filter.h>
#include <vlc_variables.h>

#include "AudioTapPlugin.h"

#include <atomic>

namespace {

// So se compara o endereco, nunca se acessa: o player pode ja ter sido destruido.
std::atomic<const void*> g_player{nullptr};
std::atomic<TapCallback> g_callback{nullptr};   // funcao do exe, que vive ate o fim do processo
std::atomic<unsigned>    g_opened{0};

block_t* pass(filter_t* filter, block_t* block) {
    // filtro -> saida de audio -> libvlc_media_player_t
    const vlc_object_t* output = filter->obj.parent;
    const void* player = output ? output->obj.parent : nullptr;
    if (player && player == g_player.load(std::memory_order_acquire) && block->i_pts > VLC_TICK_INVALID) {
        const audio_format_t& f = filter->fmt_in.audio;
        if (const TapCallback callback = g_callback.load())
            callback(player, (unsigned)(uintptr_t)filter->p_sys, reinterpret_cast<const float*>(block->p_buffer),
                     block->i_nb_samples, f.i_channels, f.i_rate, block->i_pts);
    }
    return block;
}

int open(vlc_object_t* object) {
    auto* filter = reinterpret_cast<filter_t*>(object);
    // O VLC ja trabalha em float neste ponto; se um dia nao, ele converte.
    filter->fmt_in.audio.i_format = VLC_CODEC_FL32;
    aout_FormatPrepare(&filter->fmt_in.audio);
    filter->fmt_out.audio   = filter->fmt_in.audio;
    filter->p_sys           = reinterpret_cast<filter_sys_t*>((uintptr_t)++g_opened);   // muda a cada abertura
    filter->pf_audio_filter = pass;
    return VLC_SUCCESS;
}

} // namespace

// Antes de tocar: liga o filtro neste player. A libVLC cria em cada um uma opcao
// "audio-filter" vazia, que esconde a de libvlc_new.
extern "C" __declspec(dllexport) void dfiptv_tap_attach(void* player) {
    var_SetString(static_cast<vlc_object_t*>(player), "audio-filter", MODULE_STRING);
}

// Escolhe o player ouvido (nullptr = nenhum).
extern "C" __declspec(dllexport) void dfiptv_tap_listen(const void* player, TapCallback callback) {
    g_callback = callback;
    g_player.store(player, std::memory_order_release);
}

vlc_module_begin()
    set_shortname("DFiptv tap")
    set_description("DFiptvPlayer audio tap")
    set_capability("audio filter", 0)
    set_callbacks(open, nullptr)
    add_shortcut(MODULE_STRING)
vlc_module_end()
