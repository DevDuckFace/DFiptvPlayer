#pragma once
// CAMADA: UI. Tela "Playlists": um card por lista, com Abrir em destaque e as
// outras ações (checar, atualizar, renomear, remover) num menu.

#include "ui/AppState.h"

namespace dfiptv::ui {

class PlaylistPanel {
public:
    explicit PlaylistPanel(ViewContext& ctx) : m_ctx(ctx) {}
    // Desenha a tela. Devolve o id da playlist pedida para abrir (ou vazio).
    std::string draw();
    // Baixa e adiciona uma playlist (diálogo e --add-playlist). `open`: abre a lista no fim.
    void startAdd(const std::string& src, const std::string& name, models::ChannelType type, bool open);
    void requestAdd() { m_formError.clear(); m_wantAdd = true; }

private:
    void drawCard(const models::Playlist& pl, float width, float height);
    void drawAddDialog();
    void drawRenameDialog();
    void drawRemoveDialog();
    void removePlaylist(const std::string& id);

    ViewContext& m_ctx;
    std::string  m_openRequest;
    std::string  m_targetId;            // playlist do diálogo de renomear/remover
    std::string  m_formError;
    char         m_source[1024] = {};
    char         m_name[128] = {};
    char         m_renameBuf[128] = {};
    std::string  m_addedOpen;           // recém-adicionada, para abrir no próximo quadro
    int          m_addToken = 0;        // muda ao cancelar: descarta o download em andamento
    bool         m_adding = false, m_closeAdd = false;
    int          m_formType = 0;        // 0 TV, 1 Rádio
    bool         m_wantAdd = false, m_wantRename = false, m_wantRemove = false;
};

} // namespace dfiptv::ui
