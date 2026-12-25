#pragma once
#include "player/VideoSurface.h"

#include <memory>
#include <string>
#include <vector>

namespace dfiptv::player {

// Um stream libVLC desenhado numa janela-filha.
//
// Modelo de threads: nenhuma chamada libvlc_* acontece na thread de UI. Cada
// player tem uma thread de trabalho propria; os metodos abaixo so registram o
// que se quer (o ultimo pedido vale) e as consultas leem um snapshot em
// memoria, atualizado por eventos do libVLC e por uma leitura periodica do
// worker. So as operacoes de janela (attach, setBounds, setVisible, destruir)
// rodam na thread de UI, e sao as unicas que exigem ser chamadas dela.
class VlcPlayer {
public:
    // Servidor que recusou a negociacao TLS. `origin` e o primeiro servidor que a mesma
    // thread do VLC procurou: o da URL do canal quando a recusa vem de um redirecionamento.
    struct TlsRefusal { std::string origin, host; };
    static unsigned tlsRefusalCount();                               // desde o inicio do processo
    static std::vector<TlsRefusal> tlsRefusalsSince(unsigned count); // as mais recentes que `count`

    // Opcao de midia que evita uma queda do VLC (3.0.21 e 3.0.24) em servidores com
    // TLS 1.2 e HTTP/2. O VLC comeca a enviar antes de a negociacao terminar (TLS
    // False Start), e a thread que recebe zera o buffer da que envia: 0xC0000005 em
    // libgnutls_plugin. O False Start so existe com troca de chaves ECDHE/DHE, entao
    // ela sai da lista. TLS 1.3 e a verificacao do certificado nao mudam; em TLS 1.2
    // perde-se o sigilo futuro (forward secrecy). Servidor que so aceita ECDHE recusa:
    // aparece em tlsRefusalsSince(), e quem abriu tenta de novo com avoidFalseStart = false.
    static constexpr const char* kNoFalseStart =
        ":gnutls-priorities=NORMAL:-ECDHE-RSA:-ECDHE-ECDSA:-DHE-RSA";

    enum class State { Idle, Opening, Buffering, Playing, Paused, Stopped, Ended, Error };

    struct Options {
        std::string title;
        // Vazios por padrao: so vao para a rede se o canal pedir (#EXTVLCOPT).
        std::string httpReferrer;
        std::string userAgent;
        bool        lowLatency   = true;
        int         volume       = 80;
        int         networkCacheMs = 0;   // 0 => derivado de `lowLatency`
        int         maxHeight    = 0;     // teto de resolucao em HLS/DASH; 0 = sem teto
        int         maxKbps      = 0;     // teto de bitrate em HLS/DASH; 0 = sem teto
        bool        hwDecode     = true;  // decodificacao por hardware quando houver
        int         decodeThreads = 0;    // threads por decodificador; 0 = o VLC escolhe (ate 6)
        bool        avoidFalseStart = true;  // ver kNoFalseStart
    };

    VlcPlayer() = default;
    // Se ainda nao foi fechado, fecha e espera ate 1,8 s (processando mensagens).
    ~VlcPlayer();

    VlcPlayer(const VlcPlayer&)            = delete;
    VlcPlayer& operator=(const VlcPlayer&) = delete;

    // Cria a janela de video e a thread de trabalho. O libVLC em si e iniciado
    // no worker: se falhar, state() vira Error e initFailed() true.
    bool attach(void* parentHwnd);

    // --- comandos (retornam na hora) ----------------------------------------
    void play(const std::string& url, const Options& opts);
    void stop();
    void setPaused(bool paused);
    void setVolume(int volume);             // 0..200
    // Liga ou silencia o som deste canal, na hora, sem afetar os outros.
    void setAudioEnabled(bool enabled);
    // Para de decodificar video mantendo o stream (aba fora da vista).
    void setVideoEnabled(bool enabled);
    // Linha de log escrita pelo worker (gravar em disco na UI custa ms).
    void log(const std::string& line);

    // --- fechamento ---------------------------------------------------------
    // Esconde a janela e para o stream em segundo plano. Depois disso, espere
    // closed() antes de destruir o objeto (a janela so pode sumir apos o stop).
    void beginClose();
    bool closed() const;
    // Espera todos fecharem, sem travar quem manda mensagens a esta thread.
    static bool waitClosed(const std::vector<VlcPlayer*>& players, int timeoutMs);

    // --- snapshot -----------------------------------------------------------
    State state() const;
    bool  busy() const;             // comando play/stop pendente ou executando
    bool  playing() const;
    bool  hasVideo() const;         // ha imagem na janela; falso em radio e enquanto o video nao abre
    int   audioTrackCount() const;
    bool  audioDisabled() const;    // mudo, ou ainda sem saida de audio
    int   volume() const;
    int   outputVolume() const;     // o que o libVLC reporta; -1 sem saida
    bool  gpuDecoding() const;      // o decodificador de video atual usa a placa de video
    int   videoHeight() const;      // altura do video decodificado; 0 se nao ha
    bool  initFailed() const;
    std::string lastError() const;   // mostrar com i18n::text()

    // --- janela (thread de UI) ----------------------------------------------
    void setBounds(int x, int y, int width, int height) { m_surface.setBounds(x, y, width, height); }
    void setVisible(bool visible)                       { m_surface.setVisible(visible); }
    void setClipExclusion(int x, int y, int width, int height,
                          int x2 = 0, int y2 = 0, int width2 = 0, int height2 = 0) {
        m_surface.setClipExclusion(x, y, width, height, x2, y2, width2, height2);
    }
    void* surfaceHandle() const { return m_surface.handle(); }

    static std::string versionString();

    struct Core;   // detalhe interno, definido em VlcPlayer.cpp

private:
    std::shared_ptr<Core> m_core;   // compartilhado com a thread de trabalho
    VideoSurface          m_surface;
};

} // namespace dfiptv::player
