# DFiptvPlayer — Arquitetura

Player IPTV para Windows, derivado do DFTwitchStream (`C:\Projetos\projetoDFTwitchStream`,
que não foi modificado). Mesma base técnica: C++20, Win32, GLFW + OpenGL 3.3,
Dear ImGui (docking, v1.91.9b), libVLC 3.0.24 embutido in-process, nlohmann/json.
Versão atual: 1.5.1.

Este documento é o contrato entre as sessões de trabalho. Cada camada tem
fronteira clara: quem está fora dela só usa a interface pública descrita aqui.

---

## 1. Visão geral

```
            +-----------------------------+
            |  app/  App (janela, loop)   |   <- dono do ciclo de vida
            +--------------+--------------+
                           |
            +--------------v--------------+
            |  ui/  MainView + painéis    |   <- sessão "interface"
            +---+------------+--------+---+
                |            |        |
     +----------v--+  +------v----+  +v-----------------+
     | storage/    |  | parser/   |  | player/          |  <- sessão "VLC"
     | JSON em     |  | M3U/M3U8  |  | MultiPlayer ->   |     (player/)
     | appDataDir  |  | -> Channel|  | VlcPlayer (xN)   |
     +------+------+  +-----+-----+  +--------+---------+
            |               |                 |
            +-------+-------+-----------------+
                    |
              models/  (Channel, Playlist)   <- sem dependências
              core/    (Log, Util, Http)     <- utilitários
```

Regras de dependência (não violar):

- `models/` não inclui nada do projeto.
- `parser/`, `storage/`, `player/` **não** incluem `ui/` nem `app/`.
- `ui/` pode usar tudo acima; só `ui/` e `app/` chamam ImGui.
- `core/` não conhece nenhuma camada de domínio.
- Nada pode depender de Twitch (o código Twitch foi removido).

---

## 2. Estrutura de pastas

| Pasta | Conteúdo | Status | Quem implementa |
|---|---|---|---|
| `src/main.cpp` | Entrada (DPI, mutex, `App::init/run/shutdown`) | pronto | base |
| `src/app/` | `App` (janela GLFW, ImGui, barra de título, fila `post`/`runAsync`), `WindowChrome` (sem barra nativa) | pronto | base |
| `src/core/` | `Log` (log em `dfiptv.log`), `Util` (strings, caminhos, `appDataDir()`), `Http` (WinHTTP), `I18n` + `lang/*.inc` (textos em nove idiomas), `VlcLoader` (carrega a libVLC) | pronto | base |
| `src/models/` | `Channel`, `Playlist` | **definido** | base (ajustes: sessão parser/storage) |
| `src/parser/` | `M3uParser` — M3U/M3U8 → `Channel` | pronto | sessão **parser/storage** |
| `src/storage/` | `PlaylistStore`, `FavoritesStore` — JSON em `%LOCALAPPDATA%\DFiptvPlayer` | pronto | sessão **parser/storage** |
| `src/player/` | `VlcPlayer`, `VideoSurface`, `PlaybackQueue` (do original, reaproveitados) + `MultiPlayer` | pronto | sessão **VLC** |
| `src/checker/` | `ChannelChecker` — testa os canais de uma playlist ("Checar playlist") | pronto | sessão **checker** |
| `src/ui/` | `Theme`, `Fonts`, `TextureCache` (base); `MainView`, `PlaylistPanel`, `ChannelBrowser`, `FavoritesView` | pronto | sessão **interface** |
| `assets/` | ícone da barra (`duck.png`) e `app.ico` | herdado | — |
| `res/` | `app.rc`, manifesto, ícone do executável | herdado | — |
| `installer/` | instalador herdado (textos já trocados) | herdado | — |

Pastas de dados (runtime, fora do repositório):

- `%LOCALAPPDATA%\DFiptvPlayer\playlists.json` — metadados das playlists
- `%LOCALAPPDATA%\DFiptvPlayer\favorites.json` — ids dos canais favoritos
- `%LOCALAPPDATA%\DFiptvPlayer\dfiptv.log` — log

---

## 3. Modelos (`src/models/`)

```cpp
namespace dfiptv::models {
enum class ChannelType { Tv, Radio };

struct Channel {
    std::string id;          // hash(playlistId + url), estável; chave de favoritos
    std::string name;        // texto após a vírgula do #EXTINF (ou tvg-name)
    std::string url;         // HLS, DASH, HTTP(S), RTSP, RTP, UDP, RTMP, arquivo
    std::string logo;        // tvg-logo
    std::string group;       // group-title ("" => "Sem categoria")
    std::string tvgId;
    ChannelType type;        // parser::guessType
    std::string playlistId;
};

struct Playlist {
    std::string id, name, source;  // source: caminho local ou URL
    bool isUrl;
    int64_t addedAt;               // unix seconds
    std::vector<Channel> channels; // só em memória; não vai para playlists.json
};
}
```

Formatos e protocolos que o VLC deve tocar (`.m3u`, `.m3u8`, `.ts`, `.mp4`, `.mkv`,
`.mpg/.mpeg`, `.avi`, `.mpd`, `.mp3`, `.aac`; HLS, MPEG-DASH, HTTP/HTTPS, RTSP, RTP,
UDP, RTMP) são responsabilidade do `VlcPlayer` — o modelo só guarda a `url`.
Se a URL for uma playlist `.m3u/.m3u8` dentro de canal, isso é tratado pela sessão VLC/parser.

---

## 4. Parser (`src/parser/M3uParser.h`)

| Função | Responsabilidade |
|---|---|
| `ParseResult parseM3u(const std::string& content, const std::string& playlistId)` | Parseia texto M3U/M3U8: `#EXTM3U`, `#EXTINF` com `tvg-id`, `tvg-name`, `tvg-logo`, `group-title`; `#EXTGRP` como fallback de grupo; URL sem `#EXTINF` vira canal com nome = URL. Aceita BOM e CRLF. |
| `ParseResult loadPlaylist(const std::string& source, const std::string& playlistId)` | Lê arquivo local ou baixa URL (via `core/Http`) e chama `parseM3u`. Não bloqueia a UI: a UI chama dentro de `App::runAsync` e devolve o resultado por `App::post`. |
| `models::ChannelType guessType(const models::Channel&)` | Heurística: "radio"/"rádio" no grupo ou nome, ou URL `.aac`/`.mp3` => Radio; senão Tv. |

`ParseResult { bool ok; std::string error; std::vector<models::Channel> channels; }`

---

## 5. Storage (`src/storage/Storage.h`)

| Classe / função | Responsabilidade |
|---|---|
| `std::string dataDir()` | `util::appDataDir()` (cria a pasta se faltar). |
| `PlaylistStore` | `load()` / `save()` de `playlists.json`; `all()`, `add(Playlist)` (retorna id), `remove(id)`, `find(id)`. |
| `FavoritesStore` | `load()` / `save()` de `favorites.json`; `isFavorite(channelId)`, `toggle(channelId)`, `ids()`. |

Regras: JSON com `nlohmann/json`; escrita atômica (grava `*.tmp` e renomeia);
arquivo ausente = estado vazio, sem erro; JSON corrompido = log + backup
`*.bad` + estado vazio. Os canais de cada playlist **não** são salvos: são
reparseados a partir de `source` ao abrir o app.

---

## 6. Player (`src/player/`)

Um `VlcPlayer` por canal aberto, cada um desenhando numa janela-filha
(`VideoSurface`) dentro da janela principal, em Grade ou Abas.

**Regra principal: nenhuma chamada `libvlc_*` na thread de UI.** Um stop ou uma
abertura pode levar segundos num servidor que não responde.

- Cada `VlcPlayer` tem uma thread própria. A UI só registra o que quer (vale o
  último pedido) e lê um snapshot em memória, atualizado por eventos e a cada 250 ms.
- Só operações de janela ficam na thread de UI. A janela é destruída depois que o
  stream parou; quem espera por isso precisa atender mensagens (`VlcPlayer::waitClosed`),
  senão trava, porque a janela do VLC é filha da nossa.

### MultiPlayer (`MultiPlayer.h`)

| Método | Responsabilidade |
|---|---|
| `open(channel)` | Põe o canal na fila e o seleciona. No máximo 3 abrem ao mesmo tempo (canais não-HLS, espaçados), e um por quadro. |
| `close(id)` / `closeAll()` | Some da lista na hora; para em segundo plano. |
| `reload(id)` | Recomeça do zero: esquece falhas e o teto de qualidade da rede. |
| `select(id)` | Só o selecionado tem som; os outros seguem mudos, sem pausar. |
| `setVolume`, `setMuted` | Um volume e um mudo para o app todo. Valem para quem estiver selecionado e continuam ao trocar, abrir ou reconectar canais. Cada player tem a própria saída (DirectSound), e os mudos também recebem o volume: por isso a troca não dá um instante mais alto. |
| `place(x, y, w, h)`, `setCellGap`, `setLayout`, `setVisible` | Área, espaço entre os vídeos, Grade/Abas e visibilidade das janelas. |
| `tick()` | A cada quadro. Fila, reconexão, qualidade, janelas. Só lê memória. |
| `status()` | Um `Status` por canal: `state`, `hasVideo`, `queued`, `offline`, `error`, célula etc. |
| `setGridQuality`, `setDecoder` | Opções do usuário; os canais abertos reabrem aos poucos, dois por vez. |
| `activeStreams()` | Passar a `ThumbnailService::setPlaybackLoad()`. |

- **Reconexão:** esperas de 2, 4, 8 e 16 s; na 5ª falha seguida o canal fica
  `offline` até `reload()` ou novo `open()`.
- **Qualidade:** a melhor para canal sozinho ou selecionado em Abas (a tela cheia usa Abas).
  Lado a lado, o teto vem de `setGridQuality` e não depende de quantos canais há:

  | Nível | Altura | Bitrate |
  |---|---|---|
  | `Low` (padrão) | até 360p | 1000 kbps |
  | `Medium` | até 480p | 1500 kbps |
  | `High` | até 720p | 3000 kbps |

  Usa `adaptive-logic=fixedrate` com `adaptive-bw` (em KiB/s) e `adaptive-maxheight`: o bitrate
  vale também sem `RESOLUTION` na playlist, e se nenhuma variante couber o VLC fica com a menor.
  `highest`, usado antes, pegava a maior sem `RESOLUTION`. Mudar o teto reconecta o canal; o que
  estava sozinho reabre uma vez, 8 s depois de abrir o segundo. Canal de qualidade única não
  muda, e o player aprende a não reabri-lo por isso.
- **Placa ou processador** (`setDecoder`): com `Gpu`, o canal cujo formato a placa recusa usa a CPU
  sozinho. Na grade, com a placa, cada decodificador tem uma thread; se a placa recusar e a
  imagem passar de 480p, o canal reabre uma vez com threads automáticas. `Status::gpu` e o log dizem qual vale.
- **Internet lenta:** engasgos acumulados (5 s, descontando 0,1 s por segundo bom)
  baixam o teto daquele canal: 1080, 720, 480, 360. Depois de 5 min sem problema
  tenta um degrau acima; se engasgar de novo em até 3 min, a próxima espera dobra (máx. 40 min).
- Em Abas, a aba escondida fica com o vídeo desligado; a UI desenha o quadro "sem
  vídeo" só para a célula selecionada.

### ThumbnailService (`ThumbnailService.h`)

`request`, `state`, `path` e `version` só mexem em memória e podem ser chamados por
card e por quadro. Um pedido passa por:

1. **Sondagem** (até 32 por vez): baixa playlist e um segmento pelo WinHTTP. 404,
   recusa e DNS falham na hora e ficam 10 min de fora. Tempo esgotado ganha uma segunda
   chance, com prazo de 10 s, numa fila lenta de 4 vagas.
2. **Captura** (automática pelo número de núcleos, menos enquanto há canais tocando):
   o libVLC decodifica os bytes da memória e o primeiro quadro vira JPG de 256x144.

- Imagem de até 24 h aparece na hora; com mais de 30 min é atualizada por trás.
  `version(id)` muda quando a imagem é trocada (o caminho do arquivo não muda).
- **Não usar a rede do VLC aqui.** O HTTP/2 dele, sobre o gnutls, às vezes lê memória
  inválida e derruba o processo (0xC0000005 em `libgnutls_plugin.dll`): 8 quedas em 60
  rodadas com 30 miniaturas. Baixando pelo WinHTTP, o plugin nem é carregado. Exceções
  que ainda abrem pelo VLC: DASH, RTSP e afins, byte-range e SAMPLE-AES.
- **Dizer ao VLC qual demux usar** (`demuxFor`). Ao abrir algo que não é HLS ele testa se
  é DASH, pelo `libxml`; duas aberturas simultâneas liberam a mesma memória global duas
  vezes e corrompem o heap. Por isso formato desconhecido é capturado um por vez, e o
  `MultiPlayer` espaça a abertura de canais não-HLS (um por vez, no máximo 2 s cada).

### Queda do VLC em HTTPS (contornada)

- **Sintoma:** 0xC0000005 em `libgnutls_plugin.dll` com canal tocando.
- **Causa** (3.0.21 e 3.0.24): TLS False Start. Em servidor **TLS 1.2 com HTTP/2**, a thread
  de envio do VLC começa antes de a negociação terminar; a de recepção a conclui por
  `gnutls_handshake`, que zera o buffer que está sendo enviado.
- **Contorno:** a opção de mídia `VlcPlayer::kNoFalseStart` tira ECDHE/DHE, sem os quais não há
  False Start. Vale também para segmentos e chaves, mesmo em outro servidor. Com 12 canais
  num servidor local: 5 quedas em 5 sem ela, 0 em 5 com ela.
- **O que muda na segurança:** ela só retira cifras (de 29 para 10); TLS 1.3 e a verificação do
  certificado ficam iguais. Em TLS 1.2 perde-se o sigilo futuro.
- **Quem recusa:** servidor TLS 1.2 que só aceita ECDHE. O VLC registra a recusa e o
  nome do servidor (`VlcPlayer::tlsRefusalsSince`), e só o canal que depende dele é reaberto: o
  `MultiPlayer` reabre na hora com a negociação padrão (~1,7 s no total), sem contar como falha,
  e lembra do servidor até o app fechar. Esses, se usarem HTTP/2, **continuam com o risco antigo**.
- **Alcance** (200 servidores da iptv-org, 25/12/2026; 187 responderam): 81% são TLS 1.3, sem risco;
  5% são TLS 1.2 com HTTP/2, e metade deles aceita o contorno. 7% recusam e abrem na 2ª tentativa.
- Não adianta enfileirar nem espaçar aberturas: a disputa é dentro de uma conexão.
- **Versão nova do VLC:** rode `tests/player/tls12_server.js` sem o contorno; se 12 canais não
  derrubarem mais o VLC, a opção pode sair.

`PlaybackQueue` não é usado por ninguém (sobrou do DFTwitchStream).

### Espera das threads do VLC (`VlcWaitFix`)

- **Sintoma:** CPU alta e muito variável com vários canais, mesmo com a placa decodificando.
  Com 16 canais, mais de 100 mil trocas de contexto por segundo.
- **Causa** (3.0.21 e 3.0.24): ao carregar, a `libvlccore.dll` procura `WaitOnAddress` em
  `kernel32.dll`, mas a função fica em `kernelbase.dll`. Sem achá-la, usa uma emulação para o
  Windows 7: 32 filas para todas as threads do processo, e cada aviso acorda a fila inteira.
- **Correção:** `useNativeVlcWaits` troca em memória os três ponteiros internos (acordar uma,
  acordar todas, esperar) pelas funções do Windows. O arquivo e a assinatura não mudam. Só age na
  3.0.24 oficial e se o formato conferir por inteiro; senão nada muda e o log diz por quê.
- **Quando chamar:** com a `libvlccore.dll` recém-carregada e antes de qualquer instância do
  libVLC. Uma thread que já esperasse pela emulação ficaria presa.
- **Por que não basta fazer a busca dar certo:** nesse caminho a inicialização do VLC chama um
  ponteiro que só a emulação preenche, e a DLL nem carrega.
- **Medido** (i7-3770, RTX 3060, app com 16 canais, 4 rodadas alternadas): 38% de CPU na 1.4.0
  (31 a 51%) e 14% na 1.5.0 (12 a 16%); trocas de contexto, de 275 mil para 10 mil por segundo.
- **Desligar:** `--vlc-original-waits`.
- **Versão nova do VLC:** a correção fica inativa. Para saber se ainda é preciso, rode
  `PlayerSmoke grid` com 16 canais e veja se a CPU continua alta e variável.

### Testes (`tests/player/`)

Som se confere pelo som: `SoundCheck` (por mídia) e `PlayerSmoke sound` (volume, troca,
mudo, reconexão, qualidade, sem instante mais alto) gravam só o áudio do próprio processo. Estado de faixa não prova que saiu som.

`PlayerSmoke` tem `CMakeLists.txt` próprio e se compila fora do projeto. Modos: `ui`,
`first`, `net`, `sound`, `quality`, `load`, `loop`, `crash`, `crashplay`, `thumbs`,
`grid` (custo da grade), `options` (trocas com canais abertos) e `cycles` (acusa player preso); uso no topo
do `.cpp`. Copie os plugins preservando a data (`cp -a`): com `plugins.dat` vencido o
libVLC leva vários segundos para iniciar.

---

## 7. UI (`src/ui/`)

| Arquivo | Estado | Responsabilidade |
|---|---|---|
| `MainView` | pronto | Raiz do conteúdo: Playlists, Player, Favoritos e Config. |
| `PlaylistPanel` | pronto | Lista playlists salvas; adicionar por arquivo ou URL; remover; escolher a ativa; conduz a checagem. |
| `ChannelBrowser` | pronto | Filtro TV/Rádio; categorias (`group`) à esquerda; lista de canais com busca; checkbox de seleção múltipla; estrela de favorito. Botão **Abrir selecionados** chama `MultiPlayer::open` para cada um. |
| `FavoritesView` | pronto | Aba Favoritos: lista de `FavoritesStore`; abrir e desfavoritar. |
| `Theme`, `Fonts`, `TextureCache` | herdados | Cores, fontes, miniaturas de logo (cache de texturas). |

**Barra de controles** (`MainView::drawControlBar`): uma só, embaixo dos vídeos, em Grade e em Abas. É ImGui na
própria janela, com espaço reservado, e aparece sempre que há canal aberto. Recarregar, tela cheia e fechar
agem no canal selecionado; volume e mudo valem para o app inteiro. O volume (0 a 100) fica em `config.json`
(`"volume"`) e mexer nele tira do mudo. As dicas abrem dentro da barra, porque acima dela o vídeo as cobriria.

- **Tela cheia:** a mesma barra, por 2,5 s depois do último movimento do mouse. A janela nativa do vídeo cobre o
  que o ImGui desenha, então `cutVideo` recorta a faixa de baixo dela (`SetWindowRgn`) enquanto a barra aparece.
- **Canal selecionado na Grade:** contorno vermelho de 3 px (`col::kRing`), no espaço entre as células
  (`MultiPlayer::setCellGap`). Em Abas e em tela cheia não há contorno.

**Idiomas** (`src/core/I18n.h`): pt, en, es, fr, de, it, tr, ru e zh, um arquivo por idioma em
`src/core/lang/`, compilados no executável. Começa no idioma do Windows (ou inglês) e muda em Config.
Texto de tela só por chave. O instalador é à parte e fala só pt e en.

**Checar playlist** (`src/checker/`): testa todos os canais, inclusive os escondidos. Os fora do ar são
escondidos (`PlaylistStore::setHidden`), os que voltaram reaparecem e os incertos ficam como estavam.
Cancelada ou interrompida por falta de internet, não esconde nada. "Restaurar" traz todos de volta.

`App` expõe `post(fn)` (volta para a thread de UI) e `runAsync(fn)` (trabalho de
fundo, ex.: baixar playlist). Nunca tocar em ImGui fora da thread de UI.

---

## 8. Divisão de trabalho

| Sessão | Entrega | Arquivos que possui |
|---|---|---|
| **Base** (esta) | Projeto compila, janela vazia, camadas e contratos | tudo acima |
| **parser/storage** | `parseM3u`, `loadPlaylist`, `guessType`; `PlaylistStore`, `FavoritesStore` | `src/parser/*`, `src/storage/*` |
| **VLC** | `MultiPlayer` completo; remoção do referrer Twitch no `VlcPlayer::Options`; grade de players | `src/player/MultiPlayer.*`, ajustes em `src/player/Vlc*` |
| **interface** | `MainView` com abas, `PlaylistPanel`, `ChannelBrowser`, `FavoritesView`; integração com storage/parser/player | `src/ui/*` (exceto `Theme`, `Fonts`, `TextureCache`), `src/app/App.*` (somente para ligar painéis) |

Ordem sugerida: parser/storage e VLC em paralelo; interface depois, usando as
interfaces deste documento. (Divisão original; todas as entregas estão prontas.)

---

## 9. Build, testes e instalador

Um único script faz tudo:

```powershell
.\build.bat      # configura + compila Release, roda testes, gera dist\
```

Resultado: `dist\DFiptvPlayer-<versao>-setup.exe` (~1,8 MB).

- `build.bat` acha o `vcvars64.bat` sozinho (vswhere, depois caminhos padrão). Usa Ninja; sem Ninja, o gerador do Visual Studio.
- Dependências baixadas pelo CMake (`FetchContent`): GLFW 3.4, nlohmann/json 3.11.3, Dear ImGui v1.91.9b-docking, libVLC 3.0.24 (`.7z`, só para headers e import lib). Precisa de internet na primeira configuração.
- Pós-build de desenvolvimento: copia `libvlc.dll`, `libvlccore.dll` e `plugins/` para `build\bin`, para rodar direto do build.
- Cada execução recompila tudo: `build.bat` apaga `build\` menos as fontes em `build\_deps\*-src`.
- Testes: `tests/test_parser_storage.cpp` e `tests/test_checker.cpp`, compilados com `cl` pelo próprio `build.bat`, que para se um falhar.
- Versão: só em `project(VERSION)` no `CMakeLists.txt`; app, instalador, recursos, manifestos e nome do setup saem dela.

### Instalador (`installer/`)

- `dfiptv-pack` anexa `dist`-staging ao stub `dfiptv-setup.exe`, comprimido com LZMS. O staging contém só `DFiptvPlayer.exe`, `assets/`, README e LICENSE.
- Durante a instalação, `installer/src/VlcRuntime.cpp` baixa `https://download.videolan.org/pub/videolan/vlc/3.0.24/win64/vlc-3.0.24-win64.zip` (WinHTTP, progresso, 3 tentativas, cancelamento), confere o SHA256 fixo `fcf30850…a6323` (o publicado pela VideoLAN), extrai com `tar.exe` e copia `libvlc.dll`, `libvlccore.dll`, `vlc-cache-gen.exe` e `plugins\`. Em seguida o `vlc-cache-gen` gera `plugins\plugins.dat`, e são criados os atalhos e o desinstalador.
- Atualização por cima: `vlcRuntimeCurrent` baixa o pacote de novo se `libvlc.dll` e `libvlccore.dll` instaladas não forem exatamente da versão do instalador (3.0.24), mais antigas ou mais novas, ou se faltar arquivo ou plugin da lista branca. A pasta `vlc-update` do 1.4.0 é apagada. O download vem antes da troca dos arquivos do app.
- Dados do usuário ficam em `%LOCALAPPDATA%\DFiptvPlayer`, fora da pasta instalada; a instalação e a atualização não tocam neles.
- Para atualizar o libVLC: ler antes "Versão fixa da libVLC"; depois trocar juntos os quatro valores `DFIPTV_VLC_*` no `CMakeLists.txt` (versão, SHA256 do 7z e do zip, tamanho do zip). O instalador os recebe por `generated/VlcVersion.h`.
- Instalação silenciosa: `DFiptvPlayer-<versao>-setup.exe /S /D=<pasta>`. Se falhar, o motivo vai para `%LOCALAPPDATA%\DFiptvPlayer-setup-error.txt`. Desinstalar: `uninstall.exe /uninstall /S`.
- FFmpeg não faz parte do produto.

## 10. Convenções

- Namespace: `dfiptv` (camadas: `dfiptv::models`, `dfiptv::parser`, `dfiptv::storage`, `dfiptv::player`, `dfiptv::ui`).
- Textos da UI em português; identificadores e comentários de código em inglês ou português, sem misturar dentro do mesmo arquivo.
- Stubs marcados com `// STUB:` no topo do `.cpp`. Quem implementa remove o marcador.
- Não adicionar código de Twitch. Não alterar `projetoDFTwitchStream`.

### Plugins da libVLC (lista branca)

- `vlc/plugins.txt` é a única lista. CMake gera `build\generated\VlcPlugins.h` a partir dela; o instalador a embute, e o build de desenvolvimento copia só esses plugins para `build\bin\plugins`.
- O pacote 3.0.21 tem 367 plugins (132 MB). A lista branca tem 89; em 24/12/2026, com 83, instalados, plugins + `plugins.dat` somam 36,1 MB.
- Cobertura testada com `tests/player/PluginCheck.cpp` (ver `tests/player/README.txt`): ts, mkv, avi, mpg, mp4, mp3, aac, HLS, DASH, HTTP/HTTPS MP4 e miniaturas PNG, tanto no build de desenvolvimento quanto na instalação.
- **Conversores de áudio são obrigatórios** (`speex_resampler`, `*_channel_mixer`). Sem eles o VLC decodifica, mas o som de 44,1 kHz sai mudo numa placa de 48 kHz. O PluginCheck não percebe; use `tests/player/SoundCheck.cpp`, que mede o som emitido.
- RTMP: não verificado. Não há plugin dedicado no pacote, mas o avcodec chegou a tentar a conexão num teste e o servidor não respondeu.
- RTSP: o plugin live555 está na lista, mas nenhum servidor RTSP público respondeu a partir desta rede durante os testes; ficou sem verificação.

### Versão fixa da libVLC

- O app usa sempre a libVLC 3.0.24 da própria pasta. Não procura, não baixa e não troca versões (o atualizador do 1.4.0 foi retirado a pedido do usuário).
- **Trocar a versão do VLC exige rever antes a correção de desempenho do player, feita para a 3.0.24 exata.** Só depois troque os quatro valores `DFIPTV_VLC_*`.
- `loadVlc()` (`src/core/VlcLoader`) carrega `libvlccore.dll` e depois `libvlc.dll` por caminho completo, no começo do `main`. Nada pode chamar a libVLC antes disso. Uma pasta `vlc-update` antiga é ignorada pelo app e apagada pelo instalador e pelo desinstalador.
- O exe liga `libvlc.dll` com delay-load. O `libvlc.lib` do SDK não serve para isso, por isso o CMake gera outro.
