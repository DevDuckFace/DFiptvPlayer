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
#include <set>
#include <string>
#include <vector>

namespace dfiptv::player {

class MultiPlayer {
public:
    enum class Layout {
        Grid,   // todos os canais lado a lado (grade quadrada)
        Tabs,   // so o canal selecionado aparece, ocupando a area toda
    };

    // Qualidade dos canais lado a lado (HLS/DASH com variantes): ate 360p, 480p ou 720p,
    // com um teto de bitrate junto. Sozinho, ou selecionado em Abas, vale sempre a melhor.
    enum class GridQuality { Low = 0, Medium = 1, High = 2 };
    // Quem decodifica o video. Com Gpu, o canal cujo formato a placa nao aceita usa a CPU.
    enum class Decoder { Gpu = 0, Cpu = 1 };

    // Snapshot de um canal aberto, para a UI desenhar overlays e controles.
    struct Status {
        std::string           id;
        std::string           name;        // nome do canal
        std::string           logo;        // tvg-logo ("" se ausente)
        models::ChannelType   type;
        VlcPlayer::State      state;
        bool                  hasVideo;    // false => mostrar nome/logo no lugar do video
        bool                  playing;     // libVLC esta de fato tocando (VlcPlayer::playing)
        int                   maxHeight;   // teto de qualidade atual (0 = sem teto; 1080, 720, 480 ou 360)
        bool                  gpu;         // decodificando na placa de video (diagnostico)
        bool                  selected;    // tem o audio (e, em abas, esta visivel)
        int                   reconnects;  // tentativas de reconexao desde o ultimo Playing
        bool                  queued;      // esperando vaga para abrir (no maximo 3 abrem por vez)
        bool                  offline;     // fora do ar: desistiu apos 5 falhas; so reload() tenta de novo
        int                   videoHeight; // altura do video em exibicao (0 = sem video ainda)
        std::string           error;       // ultimo erro ("" se nenhum); mensagem de i18n: mostrar com i18n::text()
        int                   x, y, width, height;  // celula ocupada na area (pixels, relativo ao pai)
    };

    // `parentHwnd`: HWND da janela principal (App::nativeWindowHandle()).
    explicit MultiPlayer(void* parentHwnd);
    ~MultiPlayer();

    MultiPlayer(const MultiPlayer&)            = delete;
    MultiPlayer& operator=(const MultiPlayer&) = delete;

    // Nenhum metodo desta classe espera o libVLC: tudo roda no worker de cada
    // player (o destrutor e a unica excecao, com prazo de 1 s).
    //
    // Abre um canal, que passa a ser o selecionado (audio). Entra numa fila: no
    // maximo 3 abrem ao mesmo tempo. Se ja estiver aberto, so seleciona (e tenta
    // de novo se estava fora do ar). Falhas ficam no Status e em lastError();
    // o retorno e sempre true, mantido por compatibilidade.
    bool open(const models::Channel& channel);
    // Some da lista na hora; o stream para em segundo plano.
    void close(const std::string& channelId);
    void closeAll();
    // Canais que de fato consomem rede/CPU (abertos e nao fora do ar). Passe
    // para ThumbnailService::setPlaybackLoad().
    int  activeStreams() const;

    // Canais ja fechados cujo stream ainda esta parando em segundo plano.
    std::size_t closingCount() const { return m_closing.size(); }

    bool  isOpen(const std::string& channelId) const;
    std::size_t count() const { return m_players.size(); }
    // Ids na ordem em que foram abertos.
    std::vector<std::string> openIds() const;

    // Canal com audio (e, em abas, o unico visivel). Retorna false se o id nao estiver aberto.
    bool        select(const std::string& channelId);
    std::string selectedId() const;

    // Volume (0..200) e mudo unicos, do app: valem para quem estiver selecionado e
    // continuam ao trocar, abrir ou reconectar canais. O mudo nao mexe no volume.
    void setVolume(int volume);
    int  volume() const         { return m_volume; }
    void setMuted(bool muted)   { m_muted = muted; }
    bool muted() const          { return m_muted; }

    // false: esconde todas as janelas de video (ShowWindow SW_HIDE) e elas nao
    // voltam enquanto estiverem invisiveis. Os players continuam tocando e o
    // audio do selecionado segue. Use ao sair da tela de Player.
    void setVisible(bool visible) { m_visible = visible; }
    bool visible() const          { return m_visible; }

    // --- interacao com o mouse (coordenadas relativas ao pai, como place()) ---
    // Id da celula visivel sob (x, y), ou "" se nenhuma (em abas, so o selecionado).
    std::string cellAt(int x, int y) const;
    // HWND da janela de video da celula (nullptr se o id nao estiver aberto ou
    // ainda estiver na fila).
    // A janela fica desabilitada (EnableWindow FALSE): o mouse vai para o pai,
    // entao o clique chega pela janela principal e handleClick() resolve a celula.
    void* hwndOf(const std::string& channelId) const;

    // Clique: seleciona o player sob (x, y) (audio dele; os outros ficam mudos).
    // Retorna o id clicado ou "". Dispara o callback de clique, se houver.
    std::string handleClick(int x, int y);
    std::string lastClickedId() const { return m_lastClicked; }
    using ClickCallback = std::function<void(const std::string& channelId)>;
    void setClickCallback(ClickCallback cb) { m_onClick = std::move(cb); }

    // Reinicia o stream do canal, zera as falhas (tira de "fora do ar") e esquece
    // o teto de qualidade aprendido pela rede.
    bool reload(const std::string& channelId);

    void   setLayout(Layout layout);
    Layout layout() const           { return m_layout; }

    // Mudar com canais abertos os reabre aos poucos. Repetir o valor atual nao faz nada.
    void        setGridQuality(GridQuality quality);
    GridQuality gridQuality() const { return m_gridQuality; }
    void        setDecoder(Decoder decoder);
    Decoder     decoder() const     { return m_decoder; }
    // Depois de setDecoder(Cpu): nenhum canal decodifica mais na placa, nem os que estao
    // fechando. Nao espera os canais reabrirem.
    bool        gpuReleased() const;

    // Entrega o audio do canal selecionado a AudioTap::instance(), antes do volume e do
    // mudo. Ligar, desligar e trocar de canal nao reconecta ninguem.
    void setAudioTap(bool on);
    bool audioTap() const           { return m_audioTap; }

    // Area, relativa ao pai, onde os players sao distribuidos.
    void place(int x, int y, int width, int height);
    // Espaco entre os videos da Grade, em pixels (metade dele na borda de fora). Vale no proximo tick().
    void setCellGap(int px);

    // Chamar a cada quadro: posicao/visibilidade das janelas, audio, fila de
    // abertura, reconexao e qualidade. Le so memoria; nao espera o libVLC.
    void tick();

    std::vector<Status> status() const;

    // Ultimo erro global (ex.: libVLC nao inicializou); mostrar com i18n::text().
    const std::string& lastError() const { return m_lastError; }

private:
    using TimePoint = std::chrono::steady_clock::time_point;

    struct Entry {
        models::Channel            channel;
        VlcPlayer::Options         options;
        std::unique_ptr<VlcPlayer> player;
        int                        x = 0, y = 0, w = 0, h = 0;  // celula atual

        // Conexao. Fila -> abrindo -> tocando; falha -> espera -> fila; 5 falhas -> fora do ar.
        bool                       queued = true;
        bool                       opening = false;     // iniciado e ainda sem Playing
        bool                       retryPending = false;
        bool                       offline = false;
        int                        failures = 0;        // seguidas
        TimePoint                  startedAt{}, retryAt{}, playingSince{}, stalledSince{};
        std::string                error;
        unsigned                   refusalsAtStart = 0; // VlcPlayer::tlsRefusalCount() ao abrir

        // Qualidade.
        int                        wantHeight = -1;     // alvo diferente do atual, em observacao
        TimePoint                  wantSince{};
        bool                       raisedByTabs = false; // subiu para a melhor por estar em Abas
        bool                       applySetting = false; // o usuario mudou uma opcao: reabrir
        int                        loweredFrom = 0;      // altura antes de baixar o teto; 0 = nada a conferir
        bool                       switching = false;    // reaberto por opcao nova; vale ate a imagem voltar
        bool                       autoThreads = false;  // a placa recusou e a imagem e grande: threads automaticas
        TimePoint                  cpuSince{};           // desde quando decodifica na CPU com uma thread so
        bool                       singleQuality = false; // baixar o teto nao mudou nada: nao reabrir por isso

        // Rede: teto que a conexao aguenta, aprendido pelos engasgos.
        int                        netCap = 0;          // 0 = nenhum
        bool                       netChanged = false;  // reabrir com o novo teto
        TimePoint                  netSeen{}, lastTrouble{}, lastRaise{};
        double                     stallLevel = 0;      // segundos parado, esvaziando enquanto toca
        std::chrono::minutes       raiseWait{5};        // quanto esperar para tentar subir
    };

    Entry*       find(const std::string& id);
    const Entry* find(const std::string& id) const;
    void         setSelected(const std::string& id);     // todo lugar que muda m_selected passa aqui
    void         layoutCells();                          // calcula x,y,w,h de cada entry
    int          targetHeight(const Entry& e) const;     // 0 = melhor; pela grade e pelo teto da rede
    void         start(Entry& e);
    // Por que um canal falhou: chave de texto para a tela, frase para o log.
    struct Reason { const char* key; const char* log; };
    void         fail(Entry& e, const Reason& reason, TimePoint now);
    void         updateHealth(Entry& e, TimePoint now);
    bool         retryWithDefaultTls(Entry& e, TimePoint now);
    void         startQueued();
    void         updateNetwork(Entry& e, TimePoint now); // engasgos -> teto da rede
    void         lowerForNetwork(Entry& e, TimePoint now);
    void         updateQuality(TimePoint now);
    bool         needsMoreThreads(Entry& e, TimePoint now);
    void         retire(std::unique_ptr<Entry> e);
    void         reapClosed();

    void*                                  m_parent;
    std::vector<std::unique_ptr<Entry>>    m_players;   // ordem de abertura
    std::vector<std::unique_ptr<VlcPlayer>> m_closing;  // parando; a janela so e destruida depois
    TimePoint                              m_lastReopen{};
    std::set<std::string>                  m_defaultTlsHosts;  // so aceitam a negociacao padrao do VLC
    std::string                            m_selected;
    Layout                                 m_layout = Layout::Grid;
    GridQuality                            m_gridQuality = GridQuality::Low;
    Decoder                                m_decoder = Decoder::Gpu;
    int                                    m_volume = 80;
    bool                                   m_muted = false;
    bool                                   m_audioTap = false;
    bool                                   m_visible = true;
    std::string                            m_lastClicked;
    ClickCallback                          m_onClick;
    int                                    m_cellGap = 2;
    int                                    m_x = 0, m_y = 0, m_w = 0, m_h = 0;
    std::string                            m_lastError;
};

} // namespace dfiptv::player
