#pragma once
// CAMADA: CHECKER. Testa canais de uma playlist ("Checar playlist") e classifica
// cada um como Online, Offline ou Unknown. Não remove nada: quem decide esconder
// é a UI, via PlaylistStore::hideChannels.
//
// Uso: start(canais) numa thread de UI; progress()/results() a cada quadro.
// Nada aqui bloqueia a thread de UI. Trabalho pesado roda em threads próprias.

#include "models/Channel.h"

#include <cstddef>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace dfiptv::checker {

enum class Health { Unknown, Online, Offline };

struct Result {
    Health      health = Health::Unknown;
    std::string reason;   // diagnóstico em português; não é texto de tela (ex.: "HTTP 404 no segmento", "rede indisponível")
};

struct Progress {
    int         total = 0;
    int         done = 0;
    int         online = 0;
    int         offline = 0;
    int         unknown = 0;
    bool        running = false;
    bool        finished = false;   // terminou a fila inteira (ou abortou)
    bool        cancelled = false;
    std::string abortReason;        // preenchido se abortou por falta de rede:
                                    // nesse caso (e em cancelled) NÃO esconda canais
    std::string abortKey;           // chave para traduzir abortReason (core/Messages.h)
};

struct Options {
    int concurrency      = 48;      // workers simultâneos
    int perHostLimit     = 4;       // conexões simultâneas por host
    int firstTimeoutMs   = 6000;    // prazo por canal, 1ª tentativa
    int retryTimeoutMs   = 12000;   // prazo por canal, 2ª tentativa (fim da fila)
    int failStreakToCheckNetwork = 15; // falhas seguidas que disparam teste de rede
    // Endereços de controle para checar se a internet está no ar.
    std::vector<std::string> controlUrls = {
        "https://www.google.com/generate_204",
        "https://www.cloudflare.com/cdn-cgi/trace"};
};

class ChannelChecker {
public:
    explicit ChannelChecker(Options options = {});
    // Encerra em menos de 2 s, mesmo com requisições em andamento.
    ~ChannelChecker();

    ChannelChecker(const ChannelChecker&) = delete;
    ChannelChecker& operator=(const ChannelChecker&) = delete;

    // Inicia a checagem. Ignorado se já estiver rodando; depois de terminar ou
    // cancelar, começa outra do zero. Ids repetidos contam uma vez em `total`.
    void start(std::vector<models::Channel> channels);
    // Cancela já: progress() passa a finished+cancelled e nada mais muda.
    void cancel();
    Progress progress() const;
    // Cópia do mapa id -> resultado (canais ainda não testados não aparecem).
    std::unordered_map<std::string, Result> results() const;

    // Detalhe de implementação (público só para as funções internas do .cpp).
    struct State;

private:
    std::shared_ptr<State> m_state;
};

} // namespace dfiptv::checker
