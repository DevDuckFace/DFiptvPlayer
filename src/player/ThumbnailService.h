#pragma once
// CAMADA: PLAYER. Miniaturas ao vivo dos canais.
//
// Um pedido passa por duas filas:
//   1. sondagem: um GET curto que descarta canal morto e radio, e em HLS ja acha
//      a menor variante. Barata, entao muitas rodam ao mesmo tempo;
//   2. captura: um player libVLC oculto e sem audio espera o primeiro quadro e
//      grava 256x144 em JPG. Cara, entao poucas rodam ao mesmo tempo.
// Os arquivos ficam em %TEMP%\DFiptvPlayer\thumbs\<channelId>.jpg.
//
// Thread-safe. Os metodos so mexem em memoria (sem disco nem rede), entao podem
// ser chamados por card e por quadro na thread de UI.

#include "models/Channel.h"

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

namespace dfiptv::player {

class ThumbnailService {
public:
    enum class State {
        Pending,   // na fila (ou id desconhecido / cancelado)
        Running,   // stream abrindo / esperando quadro
        Done,      // ha imagem para mostrar (pode estar sendo atualizada por tras)
        Failed,    // canal nao respondeu ou nao deu imagem
        NoVideo,   // stream sem faixa de video (radio)
    };

    struct Options {
        int         concurrency = 0;      // capturas simultaneas: 0 = automatico, ou 1..32
        int         width       = 256;
        int         height      = 144;
        int         timeoutSec  = 10;     // limite total da captura de um canal
        int         noDataMs    = 4000;   // nem comecou a tocar nesse prazo => descarta
        int         cacheMinutes = 30;    // mais velha que isso: aparece, mas e atualizada por tras
        std::string dir;                  // vazio => %TEMP%\DFiptvPlayer\thumbs
    };

    explicit ThumbnailService(Options options = {});
    // Cancela tudo e encerra em ate 0,8 s.
    ~ThumbnailService();

    ThumbnailService(const ThumbnailService&)            = delete;
    ThumbnailService& operator=(const ThumbnailService&) = delete;

    enum class Priority { High, Low };

    // Enfileira o canal. High (cards visiveis): LIFO, o ultimo pedido roda primeiro.
    // Low (pre-busca da proxima tela): vai ao fim da fila.
    // Ja pendente, rodando, em cache ou em quarentena (falhou ha menos de 10 min): nao faz nada.
    // Imagem de ate 24 h aparece na hora; se tiver mais de 30 min, e atualizada por tras.
    void request(const models::Channel& channel);                         // = High
    void request(const models::Channel& channel, Priority priority);

    // Caminho UTF-8 do JPG do canal, ou "" se nao houver imagem.
    std::string path(const std::string& channelId) const;
    // Muda a cada nova captura do canal (0 = sem imagem). O caminho e sempre o
    // mesmo, entao quem guarda a textura deve recarregar quando isto mudar.
    unsigned    version(const std::string& channelId) const;
    State       state(const std::string& channelId) const;

    // Recaptura os canais informados. A imagem antiga continua ate a nova ficar pronta.
    void refresh(const std::vector<models::Channel>& channels);

    // Esquece o pedido de um canal pendente ou em andamento (volta a "desconhecido").
    void cancel(const std::string& channelId);
    // Cancela pendentes e em andamento (miniaturas ja prontas sao mantidas).
    void cancelAll();

    // Esvazia a fila e apaga os JPG do cache (em segundo plano).
    void clearCache();

    // Capturas simultaneas: 1..32, ou 0 = automatico (pelo numero de nucleos,
    // cedendo a vez enquanto houver streams tocando). concurrency() devolve o
    // limite em vigor agora.
    void setConcurrency(int n);
    int  concurrency() const;
    // Quantos streams estao tocando no player (MultiPlayer::activeStreams()).
    void setPlaybackLoad(int activeStreams);

    const std::string& dir() const { return m_dir; }

    struct Impl;   // detalhe interno, definido em ThumbnailService.cpp

private:
    std::shared_ptr<Impl> m_impl;   // compartilhado com as threads de trabalho
    std::string           m_dir;
};

} // namespace dfiptv::player
