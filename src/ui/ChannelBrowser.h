#pragma once
// CAMADA: UI. Tela de uma playlist: coluna de categorias (com "Todos" e
// contagem) à esquerda e grade de cards de canal à direita. Também expõe a
// grade reutilizada pela aba Favoritos.

#include "ui/AppState.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace dfiptv::ui {

// Modo de teste: rola a grade sozinha (ativado por --auto-scroll).
inline bool g_debugAutoScroll = false;

// Grade responsiva de cards (virtualizada com ImGuiListClipper).
// `selected`: ids marcados (multi-seleção). `removeOut` recebe o id pedido para
// remover (o chamador aplica). `wantPlayer` vira true se um canal foi aberto
// com o player vazio (o chamador leva o usuário para a seção Player).
void drawChannelGrid(ViewContext& ctx, const std::vector<const models::Channel*>& items,
                     std::vector<std::string>& selected, bool showRemove,
                     std::string& removeOut, bool& wantPlayer);

class ChannelBrowser {
public:
    explicit ChannelBrowser(ViewContext& ctx) : m_ctx(ctx) {}
    // `back` vira true ao pedir voltar à lista de playlists.
    void draw(bool& back, bool& wantPlayer);

private:
    struct GroupEntry {
        std::string name;
        std::size_t count;
    };

    void rebuild();
    void drawToolbar(bool& wantPlayer);
    void drawGroups();

    ViewContext& m_ctx;
    char         m_search[128] = {};
    int          m_typeFilter = 0;          // 0 todos, 1 TV, 2 rádio
    bool         m_allGroups = true;
    std::string  m_group;
    std::vector<std::string> m_selected;     // ordem de seleção

    std::vector<GroupEntry>             m_groups;
    std::size_t                         m_totalCount = 0;
    std::vector<const models::Channel*> m_filtered;

    bool        m_dirty = true;
    uint64_t    m_builtVersion = ~0ull;
    std::string m_builtPlaylist;
};

} // namespace dfiptv::ui
