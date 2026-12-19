#pragma once
// CAMADA: PLAYER. Miniaturas ao vivo dos canais.
//
// Cada canal entra numa fila; um pool de players libVLC ocultos e sem audio
// abre o stream, espera o primeiro quadro, tira um snapshot ~320x180 em JPG e
// fecha. Os arquivos ficam em %TEMP%\DFiptvPlayer\thumbs\<channelId>.jpg.
//
// Thread-safe: todos os metodos podem ser chamados da thread de UI; nenhum
// bloqueia por rede (o trabalho pesado roda nos workers).

#include "models/Channel.h"

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

namespace dfiptv::player {

class ThumbnailService {
public:
    enum class State {
        Pending,   // na fila (ou id desconhecido)
        Running,   // stream abrindo / esperando quadro
        Done,      // snapshot salvo
        Failed,    // timeout, erro de stream ou cancelado
        NoVideo,   // stream sem faixa de video (radio)
    };

    struct Options {
        int         concurrency = 12;     // 1..32 workers ativos
        int         width       = 256;
        int         height      = 144;
        int         timeoutSec  = 6;      // limite total por canal
        int         noDataMs    = 4000;   // sem nenhum quadro nesse prazo => descarta
        int         cacheMinutes = 30;    // miniatura mais nova que isso e reutilizada sem recapturar
        std::string dir;                  // vazio => %TEMP%\DFiptvPlayer\thumbs
    };

    explicit ThumbnailService(Options options = {});
    // Cancela tudo e encerra os workers (menos de 2 s).
    ~ThumbnailService();

    ThumbnailService(const ThumbnailService&)            = delete;
    ThumbnailService& operator=(const ThumbnailService&) = delete;

    enum class Priority { High, Low };

    // Enfileira o canal. High (cards visiveis): LIFO, o ultimo pedido roda primeiro.
    // Low (pre-busca da proxima tela): vai ao fim da fila.
    // Ja pendente, rodando, pronto, em cache ou em quarentena (falhou ha menos de 10 min): nao faz nada.
    void request(const models::Channel& channel);                         // = High
    void request(const models::Channel& channel, Priority priority);

    // Caminho UTF-8 do JPG do canal, ou "" se o arquivo nao existir.
    std::string path(const std::string& channelId) const;
    State       state(const std::string& channelId) const;

    // Apaga as miniaturas dos canais informados e recaptura todas.
    void refresh(const std::vector<models::Channel>& channels);

    // Cancela um canal pendente ou em andamento (pronto/NoVideo: nada muda).
    void cancel(const std::string& channelId);
    // Cancela pendentes e em andamento (miniaturas ja prontas sao mantidas).
    void cancelAll();

    // Limite de canais capturados ao mesmo tempo (clampado em 1..32).
    void setConcurrency(int n);
    int  concurrency() const;

    const std::string& dir() const { return m_dir; }

    // Estado interno (definido em ThumbnailService.cpp). Publico so para os
    // helpers de arquivo; nao usar de fora.
    struct Impl;

private:
    std::unique_ptr<Impl> m_impl;
    std::string           m_dir;
    int                   m_cacheMinutes = 30;
};

} // namespace dfiptv::player
