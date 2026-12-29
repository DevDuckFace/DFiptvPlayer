#pragma once
// CAMADA: SUBTITLES. Legenda automática traduzida do canal selecionado.
// Tudo roda neste PC, num processo auxiliar: áudio e texto nunca saem dele nem vão para o log.
//
// Não inclui ui/, app/ nem player/: o áudio vem de uma AudioInput, que quem monta o app liga
// ao player. O serviço segue o canal ouvido sozinho; ninguém precisa avisar que ele mudou.
//
// Todos os métodos podem ser chamados de qualquer thread e nenhum espera o processo auxiliar.

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace dfiptv::subtitles {

struct AudioBlock {
    std::vector<float> mono;             // -1..1
    int                rate = 0;         // Hz
    int64_t            pts = 0;          // µs, relógio de AudioInput::now: quando a 1ª amostra é ouvida
    unsigned           source = 0;
    bool               restart = false;  // não continua o bloco anterior
};

// De onde vem o áudio (player::AudioTap). `read` roda numa thread só do serviço; as outras,
// em qualquer uma.
struct AudioInput {
    std::function<bool(std::vector<AudioBlock>& out, std::chrono::milliseconds wait)> read;
    std::function<int64_t()>  now;
    std::function<unsigned()> source;     // canal ouvido; 0 = nenhum. Muda na hora da troca e não se repete
    std::function<bool()>     available;  // false: falta o plugin de som do VLC
};

struct Caption {
    std::string text;               // já no idioma de destino, sem quebra de linha; "" = nada a mostrar
    std::size_t stableBytes = 0;    // quantos bytes do começo de `text` não mudam mais nesta frase
    std::string spokenLanguage;     // "en", "pt"...; "" enquanto não foi detectado
    bool        final = false;      // false: as últimas palavras ainda podem mudar
    bool        translated = false; // false: a fala já estava no idioma de destino
    unsigned    source = 0;         // canal ouvido (AudioInput::source)
    uint64_t    phrase = 0;         // muda a cada frase nova; igual = a mesma frase crescendo
    uint64_t    revision = 0;       // muda sempre que qualquer campo muda
};

// O motor limita o texto ao que cabe em duas linhas curtas, com letra normal. Quem desenha
// só quebra a linha. Fala mais longa vira frases seguidas, sem cortar. Ideograma conta em dobro.
inline constexpr int kMaxCaptionColumns = 84;

// Medidas para diagnóstico: só números, nunca texto.
struct Stats {
    int      partialMs = 0;    // de ouvir a fala até o texto parcial ficar pronto; negativo = antes
    int      translateMs = 0;  // idem, até a tradução (última frase)
    uint64_t droppedMs = 0;    // áudio descartado para não acumular atraso
    bool     behind = false;   // nos últimos 10 s, parte da fala ficou sem legenda: a placa está ocupada. Sempre false com algum modelo na RAM: aí o atraso é esperado
};

enum class ModelKind { Translate, Speech };

// Um dos dois modelos: o padrão do pacote ou um .gguf que a pessoa apontou, que fica onde está.
struct ModelStatus {
    enum class Test {
        None,       // nada em teste
        Testing,    // conferindo e experimentando `testing`; a legenda para enquanto isso
        Accepted,   // o último escolhido passou e já é o `chosen`
        Rejected,   // não passou: ver reasonKey. Continua valendo o que estava
        NeedsCompanion,   // `testing` abriu, mas não ouve sem o arquivo de áudio dele (mmproj): chooseCompanion(). Não é recusa.
                          // Com reasonKey, o que acabou de ser apontado não abre ou está incompleto; dá para apontar outro
    };
    std::string              chosen;       // caminho escolhido e aceito; "" = padrão
    std::string              name;         // nome que o modelo em uso dá a si mesmo
    uint64_t                 bytes = 0;    // tamanho do modelo em uso
    Test                     test = Test::None;
    std::string              testing;      // caminho do último testado (Testing, Accepted ou Rejected)
    std::string              reasonKey;    // "subtitles.model.*", só em Rejected
    std::string              companion;    // caminho do mmproj em uso com o `chosen`; "" = nenhum
    bool                     takesCompanion = false;   // o de fala escolhido roda no llama.cpp: dá para trocar o mmproj dele, ou apontar um, também se o arquivo sumiu
    std::string              companionHint;   // só em NeedsCompanion: o nome provável do arquivo que falta
    std::string              fallbackKey;  // o escolhido não pôde ser usado agora e vale o padrão. "" = tudo certo
};

// A versão do llama.cpp que traduz. O modelo de fala padrão usa sempre a original.
struct RuntimeStatus {
    enum class Step {
        Idle,
        Checking,     // perguntando ao GitHub
        UpToDate,     // não há mais nova
        Available,    // achou `found`; downloadUpdate() baixa
        Downloading,  // doneBytes de foundBytes
        Testing,      // traduzindo com ela; a legenda para enquanto isso
        Updated,      // passou e já está em uso
        Failed,       // ver reasonKey. Continua valendo a que estava
    };
    Step        step = Step::Idle;
    std::string current;            // "b13723": em uso
    std::string original;           // a do instalador. Diferente de `current` = dá para voltar
    std::string found, foundDate;   // "b13729", "2026-12-27"
    uint64_t    foundBytes = 0, doneBytes = 0;
    std::string reasonKey;          // "subtitles.update.*", só em Failed
    bool        speechToo = false;  // o modelo de fala em uso também roda nela (os do llama.cpp); o padrão, não
};

// Um pacote de idiomas do TinyASR. Cada idioma está em um pacote só.
struct TinyPack {
    std::string              id;          // "en-es-it-pt"
    std::vector<std::string> languages;   // códigos: "es", "it", "pt", "zh-Hans", "uz-Cyrl", "ar-EG"...
    uint64_t                 bytes = 0;   // do download
    bool                     installed = false;
};
// O TinyASR: outra opção de fala, que roda no processador, num programa à parte (GPL-3.0). Programa
// e pacotes são baixados à parte, só quando a pessoa pede.
struct TinyStatus {
    enum class Step {
        Idle,
        Downloading,   // doneBytes de totalBytes; em "baixar todos", também donePacks de totalPacks
        Testing,       // conferindo se abre e transcreve
        Failed,        // ver reasonKey. O que já foi baixado inteiro continua valendo
    };
    bool        inUse = false;         // a escolha de fala em uso é o TinyASR
    bool        active = false;        // e é ele que ouve: false também quando não abriu e o padrão, que usa a placa, assumiu
    std::string language = "auto";     // "auto" ou um código; o que a pessoa escolheu
    std::vector<TinyPack> packs;       // todos, em ordem fixa
    uint64_t    baseBytes = 0;         // programa, detector de idioma e de fala; 0 = já instalados
    uint64_t    allBytes = 0;          // tudo, já baixado ou não
    uint64_t    missingBytes = 0;      // o que falta para ter todos os idiomas, com a base
    uint64_t    installedBytes = 0;    // espaço ocupado no disco
    Step        step = Step::Idle;
    uint64_t    doneBytes = 0, totalBytes = 0;   // deste download
    int         donePacks = 0, totalPacks = 0;
    std::string reasonKey;             // "subtitles.tiny.*", só em Failed
    std::string detected;              // em "auto": o idioma do canal ouvido agora; "" = ainda não se sabe
    std::string missing;               // em "auto": o detectado, quando o pacote dele não foi baixado
};

// O som que vai para o modelo de fala. O que a pessoa ouve no vídeo nunca muda.
struct CaptureSound {
    int  volume = 100;            // %, de kCaptureVolumeMin a kCaptureVolumeMax
    bool cutBackground = false;   // equalização: menos grave e batida, mais voz e agudo
    bool operator==(const CaptureSound&) const = default;
};
inline constexpr int kCaptureVolumeMin = 100, kCaptureVolumeMax = 500;

class SubtitleService {
public:
    enum class State {
        Off,             // desligada
        MissingPackage,  // ligada, mas o pacote (programa e modelos) não está instalado
        Unavailable,     // ligada, mas falta o plugin de som do VLC: não há o que ouvir
        Preparing,       // abrindo o processo e carregando os modelos
        Listening,       // pronta; sem canal ou sem fala, caption() fica vazia
        Error,           // parou; ver Status::errorKey. setEnabled(false) e (true) tenta de novo
    };

    struct Status {
        State       state = State::Off;
        std::string errorKey;   // chave de i18n ("subtitles.error.*"), só em Error
    };

    virtual ~SubtitleService() = default;

    // Desligar encerra o processo auxiliar, o que devolve toda a memória dele.
    virtual void setEnabled(bool enabled) = 0;
    virtual bool enabled() const = 0;

    // Um dos nove idiomas do app: "pt", "en", "es", "fr", "de", "it", "tr", "ru", "zh".
    virtual void setTargetLanguage(const std::string& code) = 0;

    // Vale na hora, sem reabrir nada, com a legenda ligada ou não e também com busy(). Pode ser chamado a
    // cada quadro. O volume é limitado à faixa, e a escolha fica guardada pelo próprio serviço.
    virtual void         setCaptureSound(const CaptureSound& sound) = 0;
    virtual CaptureSound captureSound() const = 0;

    virtual Status  status() const = 0;
    // O que mostrar agora: nunca antes de a fala ser ouvida, e some sozinha depois de lida.
    // Confere AudioInput::source a cada chamada, então, assim que o canal muda, fica vazia, e
    // nada do canal anterior volta a aparecer, nem o que estava em tradução.
    virtual Caption caption() const = 0;
    virtual Stats   stats() const = 0;

    // Se a legenda pode funcionar nesta instalação: pacote e plugin de som no lugar. Vale também
    // com o serviço desligado. Não toca o disco.
    virtual bool installed() const = 0;
    // Só o pacote.
    virtual bool packageInstalled() const = 0;
    // O pacote foi instalado ou removido: confere de novo.
    virtual void packageChanged() = 0;
    // true enquanto o processo auxiliar segura os arquivos do pacote.
    virtual bool processRunning() const = 0;

    // Modelos e versão do llama.cpp. Funcionam com a legenda ligada ou desligada, um pedido de cada
    // vez (busy), e as escolhas ficam guardadas pelo próprio serviço. Sem o pacote, são ignorados.
    //
    // Confere, abre e experimenta o arquivo em segundo plano; só troca se passar. "" volta ao padrão
    // na hora, sem teste. Caminho em UTF-8.
    // Se há um mmproj que combina na mesma pasta, ele é usado sozinho; senão, o modelo é experimentado sem.
    virtual void        chooseModel(ModelKind kind, const std::string& path) = 0;
    // O mmproj de `testing`, em NeedsCompanion, ou para o `chosen`, se takesCompanion. Se estiver inteiro,
    // o teste começa; senão, fica em NeedsCompanion com o motivo. cancelTask() desiste, e o que valia continua.
    virtual void        chooseCompanion(ModelKind kind, const std::string& path) = 0;
    virtual ModelStatus model(ModelKind kind) const = 0;

    // Só estes dois usam a internet, e só quando chamados.
    virtual void          findUpdate() = 0;
    virtual void          downloadUpdate() = 0;   // depois de Available: baixa, confere, testa e passa a usar
    virtual void          restoreOriginal() = 0;  // na hora, sem internet
    virtual RuntimeStatus runtime() const = 0;

    // TinyASR. Nada é baixado sem ser pedido. chooseModel(Speech, "") ou outro modelo de fala aceito o
    // deixa de usar, e o que foi baixado continua no disco.
    virtual TinyStatus tiny() const = 0;
    virtual void useTiny(const std::string& language) = 0;       // "auto" ou um código já baixado; senão, não faz nada
    virtual void downloadTiny(const std::string& language) = 0;  // o pacote do idioma e o que faltar da base; depois, testa. "auto" = só a base
    virtual void downloadAllTiny() = 0;                          // só o que falta; cada pacote pronto já fica guardado
    virtual void removeTiny(const std::string& packId) = 0;      // um pacote que não está em uso; "" = todos e a base (se em uso, volta ao padrão)

    virtual bool busy() const = 0;     // testando ou baixando: os pedidos acima são ignorados
    virtual void cancelTask() = 0;     // para o teste ou o download; nada muda
};

// As chaves que os campos acima podem trazer (textos em i18n).
inline constexpr const char* kModelReasons[] = {
    "subtitles.model.unreadable",     // não existe ou não abre
    "subtitles.model.not_gguf",       // não é GGUF, ou está incompleto
    "subtitles.model.is_companion",   // apontou o mmproj no lugar do modelo
    "subtitles.model.companion_wrong",   // o arquivo apontado como mmproj não abre, não é GGUF ou está incompleto
    "subtitles.model.unsupported",    // não abriu nem só na RAM: o programa não o conhece; atualizar pode resolver
    "subtitles.model.no_audio",       // abriu, mas com este mmproj não ouve
};
inline constexpr const char* kModelFallbacks[] = {
    "subtitles.model.gone",           // o arquivo não está mais lá
    "subtitles.model.companion_gone", // o modelo está, mas o mmproj dele não
    "subtitles.model.failed",         // tinha passado, mas agora não abriu
};
inline constexpr const char* kUpdateReasons[] = {
    "subtitles.update.offline",       // sem resposta do GitHub, ou caiu no meio
    "subtitles.update.none",          // nenhuma versão com arquivo para este Windows
    "subtitles.update.corrupt",       // tamanho ou SHA256 não bate
    "subtitles.update.disk",          // sem espaço ou sem permissão
    "subtitles.update.test",          // não abriu ou não traduziu
};

inline constexpr const char* kTinyReasons[] = {
    "subtitles.tiny.offline",         // sem resposta, ou caiu no meio
    "subtitles.tiny.corrupt",         // tamanho ou SHA256 não bate
    "subtitles.tiny.disk",            // sem espaço ou sem permissão
    "subtitles.tiny.not_published",   // o programa ainda não está nos lançamentos do app
    "subtitles.tiny.failed",          // não abriu ou não transcreveu
};

// Caminhos em UTF-8. Se faltar algum arquivo, o estado é MissingPackage.
struct Paths {
    std::string helperExe;        // processo auxiliar
    std::string speechDlls;       // pasta das DLLs do NeMo
    std::string llamaDlls;        // pasta das DLLs do llama.cpp que vieram com o pacote: a fala usa o ggml delas
    std::string speechModel;      // .gguf da fala
    std::string translateModel;   // .gguf da tradução
    std::string llamaServer;      // pasta do llama-server.exe que traduz
    std::string dataDir;          // onde guardar as escolhas e as versões baixadas; "" = não guarda
    std::string releasesUrl;      // só para testes; "" = o repositório oficial
    std::string tinyDir;          // cópia do programa do TinyASR que o instalador deixou ao lado do app; "" = nenhuma
    std::string tinyReleasesUrl, tinyModelsUrl, tinyTable;   // só para testes; tinyTable: {"arquivo": [tamanho, "sha256"]} no lugar dos de TinyPacks.h
    int         tinyThreads = 0;   // só para testes; 0 = o de sempre
};
// O pacote que o instalador põe na pasta "legendas", ao lado do app.
Paths installedPaths();

// Começa desligada, e desligada não abre processo nem usa memória de vídeo.
std::unique_ptr<SubtitleService> createSubtitleService(const Paths& paths, AudioInput audio);

} // namespace dfiptv::subtitles
