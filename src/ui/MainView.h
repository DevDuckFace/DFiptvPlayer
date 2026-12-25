#pragma once
// CAMADA: UI. Raiz da janela: menu lateral (Playlists, Player, Favoritos, Config)
// e, à direita, só a seção escolhida.

#include "player/MultiPlayer.h"
#include "ui/AppState.h"
#include "ui/CellOverlay.h"
#include "ui/ChannelBrowser.h"
#include "ui/FavoritesView.h"
#include "ui/PlaylistPanel.h"

#include <imgui.h>

#include <memory>
#include <string>
#include <vector>

namespace dfiptv {
class App;
}

namespace dfiptv::ui {

enum class Section { Playlists, Player, Favorites, Config };

class MainView {
public:
    explicit MainView(App& app);
    ~MainView() = default;

    // Desenha o quadro (dentro do ImGui::Begin da janela raiz, abaixo da barra de título).
    void draw();

private:
    using Status = player::MultiPlayer::Status;
    using Layout = player::MultiPlayer::Layout;

    struct Settings {
        int         layout = 0;        // 0 grade, 1 abas
        int         gridQuality = 0;   // 0 baixa, 1 média, 2 alta
        int         decoder = 0;       // 0 placa de vídeo, 1 processador
        int         maxThumbs = 0;     // 0 = automático
        std::string userAgent;
        std::string language;          // "" = o do Windows
    };

    void drawSidebar(float width, bool compact);
    void drawPlaylists();
    void drawPlayer();
    void drawPlayerTabs(const std::vector<Status>& status);
    void drawVideoArea(const std::vector<Status>& status);
    void drawConfig();
    void applyLanguage();
    void applyPlayback();
public:
    // Antes das fontes: assim o atlas é montado uma vez só, já com as letras do idioma salvo.
    static void applySavedLanguage();
private:
    void updateOverlay(const std::vector<Status>& status, ImVec2 vp);
    void onOverlayAction(CellOverlay::Action action, const std::string& id, int value);
    void toggleMute(const std::string& id);
    void setFullscreen(const std::string& id);   // "" = sair
    void onPlaylistsLoaded();
    void goTo(Section section);
    void handleShortcuts();
    void runTestModes();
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
    bool                                 m_modalOpen = false;
    bool                                 m_languageChanged = false;   // aplica no fim do quadro

    std::unique_ptr<CellOverlay>         m_overlay;
    std::string                          m_overlayId;        // célula da barra atual
    unsigned long long                   m_lastHover = 0;    // último instante com o mouse na célula

    std::string                          m_fsId;             // célula em tela cheia ("" = nenhuma)
    Layout                               m_fsPrevLayout = Layout::Grid;
    std::string                          m_tabsShown;        // aba já trazida para a vista
};

} // namespace dfiptv::ui
