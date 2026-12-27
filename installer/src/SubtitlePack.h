#pragma once
// Baixa, confere e instala o pacote da legenda automática (uns 2,1 GB) ao lado do app.
// Continua de onde parou, mesmo depois de fechar o instalador.
//
// Pasta (<pasta do app>\legendas):
//   baixando\<id>.part   download incompleto
//   <id>\                item pronto: só aparece com esse nome depois de conferido por inteiro
//
// Todos os métodos voltam na hora; o trabalho roda numa thread própria.
// Nenhum texto sai daqui: o assistente traduz State e Error.

#include "subtitles/PackItems.h"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace dfiptv::setup {

using subtitles::PackItem;

enum class State {
    NotInstalled,   // nada baixado
    Paused,         // baixado em parte: start() continua
    Downloading,
    Waiting,        // a conexão falhou; tenta de novo sozinho em retryInSeconds
    Verifying,
    Installing,
    Ready,
};

// Fica junto de NotInstalled, Paused ou Waiting até a próxima ação.
enum class Error {
    None,
    NoConnection,   // não conectou: sem internet, ou um programa bloqueia o instalador
    Interrupted,    // caiu no meio, ou parou de chegar
    Certificate,    // conexão segura recusada
    Server,         // o servidor respondeu httpStatus
    WrongContent,   // veio outra coisa no lugar do arquivo (página de login da rede, por exemplo)
    NoSpace,        // faltam needBytes - freeBytes
    Disk,           // não conseguiu gravar
    Corrupt,        // o SHA256 não bateu duas vezes
    Extract,
    Busy,           // outro instalador já está mexendo no pacote
};

struct Status {
    State         state = State::NotInstalled;
    Error         error = Error::None;
    int           httpStatus = 0;
    std::string   host;                             // servidor da última tentativa
    std::uint64_t doneBytes  = 0, totalBytes = 0;   // download do pacote inteiro
    std::uint64_t needBytes  = 0, freeBytes  = 0;   // espaço que ainda falta ocupar, e o livre
    double        bytesPerSecond   = 0;
    double        verifyFraction   = 0;             // 0..1 em Verifying
    int           idleSeconds      = 0;             // em Downloading: conexão aberta, mas sem chegar nada
    int           retryInSeconds   = 0;             // em Waiting ou com idleSeconds
    bool busy() const { return state != State::NotInstalled && state != State::Paused && state != State::Ready; }
};

// Só os testes mudam.
struct PackOptions {
    bool   allowHttp    = false;
    double stallSeconds = 30;     // sem nenhum byte por esse tempo, derruba a conexão
    double retryScale   = 1;      // multiplica as esperas entre tentativas
};

class SubtitlePack {
public:
    SubtitlePack(const std::filesystem::path& appDir, std::vector<PackItem> items, PackOptions options = {});
    ~SubtitlePack();              // para o trabalho; o que já baixou fica guardado
    SubtitlePack(const SubtitlePack&) = delete;
    SubtitlePack& operator=(const SubtitlePack&) = delete;

    void start();                 // confere o que já está lá e baixa ou continua o resto
    void cancel();                // para e guarda o que já veio

    Status status() const;
    bool   ready() const { return status().state == State::Ready; }

private:
    enum class Fetch { Ok, Cancelled, Retry, Fatal };
    enum class Check { Good, Bad, Unreadable };
    void  download();
    Fetch fetch(const PackItem& item, const std::filesystem::path& part);
    Check verify(const PackItem& item, const std::filesystem::path& file);
    bool  install(const PackItem& item, const std::filesystem::path& part);
    bool  itemReady(const PackItem& item) const { return subtitles::itemReady(m_app, item); }
    std::filesystem::path itemDir(const PackItem& item) const { return subtitles::itemDir(m_app, item.id); }
    std::filesystem::path partOf(const PackItem& item) const { return m_dir / L"baixando" / (item.id + ".part"); }
    // Recalcula bytes, espaço e, se o trabalho acabou, o estado, pelo que está no disco.
    void  rescan(Error keep, bool finished = true);
    bool  sleepFor(double seconds, bool countdown);
    void  setState(State s);
    void  setError(Error e, int http = 0);

    const std::filesystem::path m_app, m_dir;
    const std::vector<PackItem> m_items;
    const PackOptions           m_options;
    std::atomic<bool>           m_cancel{false};
    std::mutex                  m_jobMutex;      // protege m_thread
    std::thread                 m_thread;
    mutable std::mutex          m_mutex;         // protege m_status
    Status                      m_status;
};

} // namespace dfiptv::setup
