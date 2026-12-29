#pragma once
// CAMADA: UI. Raiz da janela: menu lateral (Playlists, Player, Favoritos, Config)
// e, à direita, só a seção escolhida.

#include "player/MultiPlayer.h"
#include "ui/AppState.h"
#include "ui/ChannelBrowser.h"
#include "ui/FavoritesView.h"
#include "subtitles/SubtitleService.h"
#include "ui/PlaylistPanel.h"
#include "ui/SubtitleCapture.h"
#include "ui/SubtitleLook.h"
#include "ui/SubtitleModels.h"
#include "ui/SubtitleView.h"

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
    ~MainView();

    // Desenha o quadro (dentro do ImGui::Begin da janela raiz, abaixo da barra de título).
    void draw();

private:
    using Status = player::MultiPlayer::Status;
    using Layout = player::MultiPlayer::Layout;

    struct Settings {
        int         layout = 0;        // 0 grade, 1 abas
        int         gridQuality = 0;   // 0 baixa, 1 média, 2 alta
        int         decoder = 0;       // 0 placa de vídeo, 1 processador
        int         volume = 80;       // 0..100, um só para o app
        int         maxThumbs = 0;     // 0 = automático
        std::string userAgent;
        std::string language;          // "" = o do Windows
        bool        subtitles = false;
        std::string subtitleLanguage;  // "" = o do app
        SubtitleStyle subtitleStyle;
    };

    void drawSidebar(float width, bool compact);
    void drawPlaylists();
    void drawPlayer();
    void drawPlayerTabs(const std::vector<Status>& status);
    void drawVideoArea(const std::vector<Status>& status, ImVec2 size);
    // Barra única do canal selecionado: fixa embaixo dos vídeos e, em tela cheia, só com o mouse em movimento.
    void drawControlBar(const std::vector<Status>& status, ImVec2 size);
    void drawFullscreen(const std::vector<Status>& status);
    void cutVideo(const std::string& id, int bottom);   // tira da janela do vídeo a faixa de baixo; com 0, ela fica inteira
    // Legendas automáticas.
    void syncSubtitles(const std::vector<Status>& status);   // canal, idioma e texto do momento
    bool subtitlesOn() const;                                // ligadas e instaladas
    bool videosOnCpu() const;                                // o único lugar que decide entre placa e processador
    void updateDecoder(bool byHand = false);                 // byHand: a pessoa escolheu na Config, sem espera nem aviso
    const char* decoderNotice();                             // o aviso da troca, enquanto vale; "" sem aviso
    void setSubtitles(bool on);                              // sem o pacote, explica como instalar
    bool subtitlesMissing() const;                           // o pacote não foi instalado
    void drawSubtitleDialog();
    void drawSubtitleConfig();
    i18n::Lang subtitleLanguage() const;
    void drawConfig();
    void applyLanguage();
    void applyPlayback();
public:
    // Antes das fontes: assim o atlas é montado uma vez só, já com as letras do idioma salvo.
    static void applySavedLanguage();
private:
    void setVolume(int volume);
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

    double                               m_saveAt = 0.0;     // quando gravar o volume novo (0 = nada a gravar)

    std::string                          m_fsId;             // célula em tela cheia ("" = nenhuma)
    ImVec2                               m_fsMouse{-1, -1};  // última posição do mouse em tela cheia
    long                                 m_fsCursor[2] = {0, 0};   // o mesmo, lido direto do Windows
    double                               m_fsBarUntil = 0.0; // a barra fica até este instante
    struct Cut {
        void* hwnd = nullptr;
        int w = 0, h = 0, bottom = 0;
        bool operator==(const Cut&) const = default;
    };
    Cut                                  m_cut;              // recorte aplicado agora
    std::unique_ptr<subtitles::SubtitleService> m_subtitles;
    SubtitleView                         m_subtitleView;
    SubtitleModels                       m_subtitleModels;
    SubtitleLook                         m_subtitleLook;
    SubtitleCapture                      m_subtitleCapture;
    int                                  m_subtitleSent = -1;        // idioma informado ao motor
    double                               m_decoderAt = -1.0;         // quando passar para a placa ou para o processador (< 0 = sem troca a fazer)
    bool                                 m_decoderSubs = false;      // as legendas estavam ligadas na última decisão
    enum class Notice { None, ToCpu, ToGpu, ModelCpu, ModelGpu };    // Model*: as legendas já estavam ligadas, mudou quem ouve
    Notice                               m_notice = Notice::None;
    double                               m_noticeUntil = 0.0;        // 0 = ainda não apareceu
    bool                                 m_askInstall = false;       // abrir o aviso neste quadro

    Layout                               m_fsPrevLayout = Layout::Grid;
    std::string                          m_tabsShown;        // aba já trazida para a vista
};

} // namespace dfiptv::ui
