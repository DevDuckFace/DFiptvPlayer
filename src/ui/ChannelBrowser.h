#pragma once
// CAMADA: UI. Tela de uma playlist (categorias à esquerda, cards à direita) e a
// grade de cards, reutilizada pela tela Favoritos.

#include "ui/AppState.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace dfiptv::ui {

// Modo de teste: rola a grade sozinha (--auto-scroll).
inline bool g_debugAutoScroll = false;

// Nome da lista separado do que não é nome: "Canal X (1080p) [Not 24/7]".
struct ChannelLabel {
    std::string name;
    std::string quality;   // "1080p"
    std::string note;      // "Restrito por região", "Nem sempre no ar"
};
ChannelLabel splitChannelName(const std::string& raw);
// group-title separado por ';' ("Comedy;Movies" são duas categorias).
std::vector<std::string> channelCategories(const models::Channel& channel);

// Grade responsiva de cards; só os visíveis são desenhados. `selected` guarda os
// ids marcados. Em Favoritos, `removeOut` recebe o id a remover (nullptr = Salvar).
void drawChannelGrid(ViewContext& ctx, const std::vector<const models::Channel*>& items,
                     std::vector<std::string>& selected, std::string* removeOut);
// Barra de ações da seleção; desenhar embaixo da grade quando houver seleção.
void drawSelectionBar(ViewContext& ctx, const std::vector<const models::Channel*>& chosen,
                      std::vector<std::string>& selected, bool canSave);
float selectionBarHeight();

class ChannelBrowser {
public:
    explicit ChannelBrowser(ViewContext& ctx) : m_ctx(ctx) {}
    void draw(bool& back);    // `back`: pediu para voltar à lista de playlists
    void selectFirst(int n);  // modo de teste

private:
    struct Group { std::string key, name; std::size_t count; };

    void rebuild();
    void drawHeader(const models::Playlist& pl, bool& back);
    void drawGroups();

    ViewContext& m_ctx;
    char         m_search[128] = {};
    char         m_groupSearch[64] = {};
    int          m_type = 0;                 // 0 todos, 1 TV, 2 rádio
    std::string  m_group;                    // chave em minúsculas; "" = todos
    std::vector<std::string> m_selected;     // na ordem em que foram marcados

    std::vector<Group>                  m_groups;
    std::size_t                         m_total = 0;
    std::vector<const models::Channel*> m_filtered;
    bool        m_dirty = true;
    bool        m_scrollTop = false;
    bool        m_escUsed = false;     // neste quadro, o Esc serviu para limpar a busca
    uint64_t    m_builtVersion = ~0ull;
    std::string m_builtPlaylist;
};

} // namespace dfiptv::ui
