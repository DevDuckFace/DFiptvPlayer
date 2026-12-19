# DFiptvPlayer — Arquitetura

Player IPTV para Windows, derivado do DFTwitchStream (`C:\Projetos\projetoDFTwitchStream`,
que não foi modificado). Mesma base técnica: C++20, Win32, GLFW + OpenGL 3.3,
Dear ImGui (docking, v1.91.9b), libVLC 3.0.21 embutido in-process, nlohmann/json.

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
| `src/core/` | `Log` (log em `dfiptv.log`), `Util` (strings, caminhos, `appDataDir()`), `Http` (WinHTTP) | pronto | base |
| `src/models/` | `Channel`, `Playlist` | **definido** | base (ajustes: sessão parser/storage) |
| `src/parser/` | `M3uParser` — M3U/M3U8 → `Channel` | **stub** | sessão **parser/storage** |
| `src/storage/` | `PlaylistStore`, `FavoritesStore` — JSON em `%LOCALAPPDATA%\DFiptvPlayer` | **stub** | sessão **parser/storage** |
| `src/player/` | `VlcPlayer`, `VideoSurface`, `PlaybackQueue` (do original, reaproveitados) + `MultiPlayer` | `MultiPlayer` **stub** | sessão **VLC** |
| `src/ui/` | `Theme`, `Fonts`, `TextureCache` (base); `MainView`, `PlaylistPanel`, `ChannelBrowser`, `FavoritesView` | `MainView` com tela vazia; demais **stub** | sessão **interface** |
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

## 6. Player (`src/player/MultiPlayer.h`)

O original DFTwitchStream abria várias lives ao mesmo tempo com uma instância
`VlcPlayer` por tab, renderizada num `VideoSurface` (janela-filha nativa) dentro
da janela principal, em modo grade ou abas. Mantemos o mesmo modelo.

| Método | Responsabilidade |
|---|---|
| `MultiPlayer(void* parentHwnd)` | Recebe o HWND de `App::nativeWindowHandle()`. |
| `bool open(const models::Channel&)` | Cria (ou reutiliza) um `VlcPlayer` para o canal e toca `channel.url`. |
| `void close(id)` / `closeAll()` | Para e libera o player. |
| `isOpen(id)`, `count()`, `openIds()` | Consulta. |
| `void tick()` | Chamar a cada quadro: `syncAudio()` de cada player, limpeza de erros. |
| `void layout(x, y, w, h)` | Distribui os players em grade dentro da área informada. |

Reaproveitados sem mudança de contrato: `VlcPlayer` (`attach`, `play`, `stop`,
`setVolume`, `setAudioEnabled`, `setVideoEnabled`, `setBounds`, `setVisible`),
`VideoSurface` e `PlaybackQueue` (início/parada fora da thread de UI).
Observação: `VlcPlayer::Options` ainda traz `httpReferrer` padrão; a sessão VLC
deve zerar esse padrão ao ligar o player aos canais IPTV.

Áudio: no Windows o volume do libVLC é do processo inteiro. Para tocar vários
canais com som individual, use `setAudioEnabled` (como o original), não `setVolume`.

---

## 7. UI (`src/ui/`)

| Arquivo | Estado | Responsabilidade |
|---|---|---|
| `MainView` | pronto (tela vazia) | Raiz do conteúdo; hoje mostra "Nenhuma playlist carregada". Troca de abas: Navegar / Favoritos. |
| `PlaylistPanel` | stub | Lista playlists salvas; adicionar por arquivo ou URL; remover; escolher a ativa. |
| `ChannelBrowser` | stub | Filtro TV/Rádio; categorias (`group`) à esquerda; lista de canais com busca; checkbox de seleção múltipla; estrela de favorito. Botão **Abrir selecionados** chama `MultiPlayer::open` para cada um. |
| `FavoritesView` | stub | Aba Favoritos: lista de `FavoritesStore`; abrir e desfavoritar. |
| `Theme`, `Fonts`, `TextureCache` | herdados | Cores, fontes, miniaturas de logo (cache de texturas). |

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
interfaces deste documento (que já estão no código como stubs).

---

## 9. Build, testes e instalador

Um único script faz tudo:

```powershell
.\build.bat      # configura + compila Release, roda testes, gera dist\
```

Resultado: `dist\DFiptvPlayer-<versao>-setup.exe` (~1,8 MB).

- `build.bat` acha o `vcvars64.bat` sozinho (vswhere, depois caminhos padrão). Usa Ninja; sem Ninja, o gerador do Visual Studio.
- Dependências baixadas pelo CMake (`FetchContent`): GLFW 3.4, nlohmann/json 3.11.3, Dear ImGui v1.91.9b-docking, libVLC 3.0.21 (`.7z`, só para headers e import lib). Precisa de internet na primeira configuração.
- Pós-build de desenvolvimento: copia `libvlc.dll`, `libvlccore.dll` e `plugins/` para `build\bin`, para rodar direto do build.
- Testes: `tests/test_parser_storage.cpp` (parser + storage), compilado com `cl` pelo próprio `build.bat`. `DFiptvPlayerSmoke` (`tests/player/`) não entra no build padrão porque precisa de libVLC real.

### Instalador (`installer/`)

- `dfiptv-pack` anexa `dist`-staging ao stub `dfiptv-setup.exe`, comprimido com LZMS. O staging contém só `DFiptvPlayer.exe`, `assets/`, README e LICENSE.
- Durante a instalação, `installer/src/VlcRuntime.cpp` baixa `https://get.videolan.org/vlc/3.0.21/win64/vlc-3.0.21-win64.zip` (WinHTTP, progresso, 3 tentativas, cancelamento), confere o SHA256 fixo `a0b7ec02…14843` (o publicado pela VideoLAN), extrai com `tar.exe` e copia `libvlc.dll`, `libvlccore.dll`, `vlc-cache-gen.exe` e `plugins\`. Em seguida o `vlc-cache-gen` gera `plugins\plugins.dat`, e são criados os atalhos e o desinstalador.
- Para atualizar o libVLC: trocar `kVlcVersion`, `kVlcPath` e `kVlcSha256` em `VlcRuntime.h` juntos.
- Instalação silenciosa: `DFiptvPlayer-<versao>-setup.exe /S /D=<pasta>`. Se falhar, o motivo vai para `%LOCALAPPDATA%\DFiptvPlayer-setup-error.txt`. Desinstalar: `uninstall.exe /uninstall /S`.
- FFmpeg não faz parte do produto.

## 10. Convenções

- Namespace: `dfiptv` (camadas: `dfiptv::models`, `dfiptv::parser`, `dfiptv::storage`, `dfiptv::player`, `dfiptv::ui`).
- Textos da UI em português; identificadores e comentários de código em inglês ou português, sem misturar dentro do mesmo arquivo.
- Stubs marcados com `// STUB:` no topo do `.cpp`. Quem implementa remove o marcador.
- Não adicionar código de Twitch. Não alterar `projetoDFTwitchStream`.

### Plugins da libVLC (lista branca)

- `vlc/plugins.txt` é a única lista. CMake gera `build\generated\VlcPlugins.h` a partir dela; o instalador a embute, e o build de desenvolvimento copia só esses plugins para `build\bin\plugins`.
- O pacote 3.0.21 tem 367 plugins (132 MB). A lista branca tem 78 (35,3 MB); instalados, plugins + `plugins.dat` somam 35,4 MB.
- Cobertura testada com `tests/player/PluginCheck.cpp` (ver `tests/player/README.txt`): ts, mkv, avi, mpg, mp4, mp3, aac, HLS, DASH, HTTP/HTTPS MP4 e miniaturas PNG, tanto no build de desenvolvimento quanto na instalação.
- RTMP: o pacote 3.0.21 não tem plugin RTMP (avio). Não funciona com este build; seria preciso outra libVLC ou outro backend.
- RTSP: o plugin live555 está na lista, mas nenhum servidor RTSP público respondeu a partir desta rede durante os testes; ficou sem verificação.
