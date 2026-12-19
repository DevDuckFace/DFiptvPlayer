#pragma once
// CAMADA: PLAYER. Abre varios canais ao mesmo tempo, cada um em uma instancia
// de VlcPlayer (libVLC, in-process), renderizados em grade ou em abas dentro
// da janela principal, como as varias lives do DFTwitchStream original.
//
// Uso tipico (a cada quadro, na thread de UI):
//   mp.place(x, y, w, h);      // area de video (abaixo da barra de abas, se houver)
//   mp.tick();                 // aplica audio/video/layout e reconecta quedas
//   for (auto& s : mp.status()) { ... desenhar nome/logo se !s.hasVideo ... }

#include "models/Channel.h"
#include "player/VlcPlayer.h"

#include <chrono>
#include <functional>
#include <cstddef>
#include <memory>
#include <string>
#include <vector>

namespace dfiptv::player {

class MultiPlayer {
public:
    enum class Layout {
        Grid,   // todos os canais lado a lado (grade quadrada)
        Tabs,   // so o canal selecionado aparece, ocupando a area toda
    };

    // Snapshot de um canal aberto, para a UI desenhar overlays e controles.
    struct Status {
        std::string           id;
        std::string           name;        // nome do canal
        std::string           logo;        // tvg-logo ("" se ausente)
        models::ChannelType   type;
        VlcPlayer::State      state;
        bool                  hasVideo;    // false => mostrar nome/logo no lugar do video
        bool                  playing;     // libVLC esta de fato tocando (VlcPlayer::playing)
        bool                  audioMuted;  // faixa de audio desativada nesta celula (libvlc_audio_get_track == -1)
        int                   maxHeight;   // teto de qualidade atual (0 = melhor, 480 = baixa)
        int                   audioTracks; // faixas de audio conhecidas pelo libVLC (0 = ainda nao)
        bool                  selected;    // tem o audio (e, em abas, esta visivel)
        int                   volume;      // 0..200, por player
        int                   reconnects;  // tentativas de reconexao desde o ultimo Playing
        std::string           error;       // ultimo erro do player ("" se nenhum)
        int                   x, y, width, height;  // celula ocupada na area (pixels, relativo ao pai)
    };

    // `parentHwnd`: HWND da janela principal (App::nativeWindowHandle()).
    explicit MultiPlayer(void* parentHwnd);
    ~MultiPlayer();

    MultiPlayer(const MultiPlayer&)            = delete;
    MultiPlayer& operator=(const MultiPlayer&) = delete;

    // Abre (ou reconecta, se ja aberto com o mesmo id) um canal. O canal novo
    // passa a ser o selecionado (audio). Retorna false so se o libVLC nao
    // puder ser inicializado; falhas de rede ficam no Status e sao retentadas.
    bool open(const models::Channel& channel);
    void close(const std::string& channelId);   // bloqueante: para o decoder
    void closeAll();

    bool  isOpen(const std::string& channelId) const;
    std::size_t count() const { return m_players.size(); }
    // Ids na ordem em que foram abertos.
    std::vector<std::string> openIds() const;

    // Canal com audio (e, em abas, o unico visivel). Retorna false se o id nao estiver aberto.
    bool        select(const std::string& channelId);
    std::string selectedId() const;

    // Mudo por player: corta a faixa de audio dessa celula (setAudioEnabled),
    // sem mexer no volume. Um player mudo nao ouve, mesmo se estiver selecionado.
    bool setMuted(const std::string& channelId, bool muted);
    bool muted(const std::string& channelId) const;

    // Volume por player (0..200). Ver nota em ARQUITETURA.md: no Windows o
    // volume do libVLC e do processo; o audio individual vem de select().
    bool setVolume(const std::string& channelId, int volume);
    int  volume(const std::string& channelId) const;

    // false: esconde todas as janelas de video (ShowWindow SW_HIDE) e elas nao
    // voltam enquanto estiverem invisiveis. Os players continuam tocando e o
    // audio do selecionado segue. Use ao sair da tela de Player.
    void setVisible(bool visible) { m_visible = visible; }
    bool visible() const          { return m_visible; }

    // --- interacao com o mouse (coordenadas relativas ao pai, como place()) ---
    // Id da celula visivel sob (x, y), ou "" se nenhuma (em abas, so o selecionado).
    std::string cellAt(int x, int y) const;
    // HWND da janela de video da celula (nullptr se o id nao estiver aberto).
    // A janela fica desabilitada (EnableWindow FALSE): o mouse vai para o pai,
    // entao o clique chega pela janela principal e handleClick() resolve a celula.
    void* hwndOf(const std::string& channelId) const;

    // Clique: seleciona o player sob (x, y) (audio dele; os outros ficam mudos).
    // Retorna o id clicado ou "". Dispara o callback de clique, se houver.
    std::string handleClick(int x, int y);
    // Roda do mouse sobre o video: muda o volume do player sob (x, y) em
    // notches * step (120 = 1 notch do Windows). Retorna false se nao ha celula.
    bool handleWheel(int x, int y, int wheelDelta, int step = 5);
    std::string lastClickedId() const { return m_lastClicked; }
    using ClickCallback = std::function<void(const std::string& channelId)>;
    void setClickCallback(ClickCallback cb) { m_onClick = std::move(cb); }

    // Reinicia o stream do canal (stop + play da mesma URL) e zera a reconexao.
    bool reload(const std::string& channelId);

    void   setLayout(Layout layout) { m_layout = layout; }
    Layout layout() const           { return m_layout; }

    // Area, relativa ao pai, onde os players sao distribuidos.
    void place(int x, int y, int width, int height);

    // Chamar a cada quadro: sincroniza audio/video/visibilidade/posicao,
    // volume e reconexao. Nao bloqueia, exceto reconexoes (play para o
    // stream anterior antes de tocar o novo).
    void tick();

    std::vector<Status> status() const;

    // Ultimo erro global (ex.: libVLC nao inicializou).
    const std::string& lastError() const { return m_lastError; }

private:
    struct Entry {
        models::Channel                       channel;
        VlcPlayer::Options                    options;
        std::unique_ptr<VlcPlayer>            player;
        int                                   volume = 80;
        bool                                  muted = false;
        int                                   reconnects = 0;
        bool                                  retryPending = false;
        std::chrono::steady_clock::time_point retryAt{};
        std::chrono::steady_clock::time_point stalledSince{};   // inicio de Opening/Buffering
        int                                   x = 0, y = 0, w = 0, h = 0;  // celula atual
        std::string                           error;
    };

    Entry*       find(const std::string& id);
    const Entry* find(const std::string& id) const;
    void         layoutCells();                       // calcula x,y,w,h de cada entry
    int          desiredMaxHeight(const Entry& e) const; // 0 = melhor qualidade, 480 = baixa
    void         scheduleRetry(Entry& e, const char* reason);
    void         reconnect(Entry& e);

    void*                                  m_parent;
    std::vector<std::unique_ptr<Entry>>    m_players;   // ordem de abertura
    std::string                            m_selected;
    Layout                                 m_layout = Layout::Grid;
    bool                                   m_visible = true;
    std::string                            m_lastClicked;
    ClickCallback                          m_onClick;
    int                                    m_x = 0, m_y = 0, m_w = 0, m_h = 0;
    std::string                            m_lastError;
};

} // namespace dfiptv::player
