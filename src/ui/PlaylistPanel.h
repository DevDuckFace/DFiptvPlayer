#pragma once
// CAMADA: UI. Painel de playlists: lista as salvas, adiciona (URL ou arquivo),
// renomeia, recarrega, remove e escolhe a playlist ativa para navegar.

#include "ui/AppState.h"

namespace dfiptv::ui {

class PlaylistPanel {
public:
    explicit PlaylistPanel(ViewContext& ctx) : m_ctx(ctx) {}
    // Lista de playlists. Devolve o id de uma playlist pedida para abrir (ou vazio).
    std::string draw();

    // Adiciona uma playlist (mesmo caminho do diálogo). Retorna o id ou "".
    std::string addFromSource(const std::string& src, const std::string& name, models::ChannelType type);

private:
    void drawForm();
    void drawItem(const models::Playlist& pl);
    void drawRemoveModal();
    void addPlaylist();
    void removePlaylist(const std::string& id);

    ViewContext& m_ctx;
    bool         m_adding = false;
    char         m_source[1024] = {};
    char         m_name[128] = {};
    std::string  m_formError;
    std::string  m_renamingId;
    char         m_renameBuf[128] = {};
    std::string  m_removeId;
    bool         m_openRemove = false;
    std::string  m_openRequest;
    int          m_formType = 0;          // 0 TV, 1 Rádio
};

} // namespace dfiptv::ui
