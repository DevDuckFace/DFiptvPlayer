#pragma once
// CAMADA: UI. Janela principal: menu lateral fixo (Playlists, Player,
// Favoritos, Config) e, à direita, só a seção escolhida.

#include "player/MultiPlayer.h"
#include <imgui.h>
#include "ui/AppState.h"
#include "ui/ChannelBrowser.h"
#include "ui/FavoritesView.h"
#include "ui/CellOverlay.h"
#include "ui/PlaylistPanel.h"

#include <map>
#include <memory>
#include <string>

namespace dfiptv {
class App;
}

namespace dfiptv::ui {

enum class Section { Playlists, Player, Favorites, Config };

class MainView {
public:
    explicit MainView(App& app);
    ~MainView() = default;

    // Desenha o conteúdo do quadro atual (dentro do ImGui::Begin da janela raiz).
    void draw();

private:
    struct Settings {
        int         layout = 0;        // 0 grade, 1 abas
        int         maxThumbs = 12;
        std::string userAgent;
    };

    void drawSidebar();
    void drawPlaylistsSection();
    void drawPlayerSection();
    void drawConfigSection();
    void drawPlayers();
    void updateOverlay(const std::vector<player::MultiPlayer::Status>& status, ImVec2 vp);
    void onOverlayAction(CellOverlay::Action action, const std::string& id, int value);
    void enterFullscreen(const std::string& id);
    void exitFullscreen();
    void loadSettings();
    void saveSettings() const;

    App&                                 m_app;
    AppState                             m_state;
    std::unique_ptr<player::MultiPlayer> m_player;
    ViewContext                          m_ctx;
    PlaylistPanel                        m_playlists{m_ctx};
    ChannelBrowser                       m_browser{m_ctx};
    FavoritesView                        m_favorites{m_ctx};
    Section                              m_section = Section::Playlists;
    std::string                          m_openPlaylistId;   // "" = lista de playlists
    Settings                             m_settings;
    std::map<std::string, int>           m_savedVolume;   // volume guardado enquanto mudo
    std::unique_ptr<CellOverlay>         m_overlay;
    std::string                          m_overlayId;      // célula da barra atual
    std::string                          m_fsId;           // célula em tela cheia ("" = nenhuma)
    player::MultiPlayer::Layout          m_fsPrevLayout = player::MultiPlayer::Layout::Grid;
    Section                              m_fsPrevSection = Section::Playlists;
    unsigned long long                   m_lastHover = 0;  // último instante com o mouse na célula
    bool                                 m_modalOpen = false;   // pop-up do ImGui aberto neste quadro
};

} // namespace dfiptv::ui
