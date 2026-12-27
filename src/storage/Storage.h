#pragma once
// CAMADA: STORAGE. Persiste em JSON dentro de util::appDataDir()
// (%LOCALAPPDATA%\DFiptvPlayer):
//   playlists.json        -> metadados das playlists (id, nome, origem, tipo, addedAt)
//   cache/<id>.json       -> canais da playlist (cache; reconstruível com reload())
//   favorites.json        -> favoritos: id estável do canal + snapshot do Channel
// Escritas são atômicas (grava *.tmp e renomeia). JSON corrompido vira *.bad
// e o estado começa vazio. Implementação: sessão "parser/storage".
//
// Os construtores aceitam um diretório alternativo (usado nos testes);
// vazio => dataDir().

#include "models/Playlist.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_set>
#include <vector>

namespace dfiptv::storage {

// Caminho da pasta de dados (criada se não existir).
std::string dataDir();

class PlaylistStore {
public:
    explicit PlaylistStore(std::string dir = {});

    // Lê playlists.json e os caches de canais. Arquivo ausente => lista vazia.
    bool load();
    // Grava playlists.json (só metadados).
    bool save() const;

    const std::vector<models::Playlist>& all() const { return m_playlists; }
    models::Playlist* find(const std::string& id);

    // Adiciona e salva metadados + cache dos canais. Gera id e addedAt se vazios.
    // Retorna o id.
    std::string add(models::Playlist playlist);
    bool rename(const std::string& id, const std::string& newName);
    // Remove metadados e cache.
    bool remove(const std::string& id);
    // Reparseia a origem (parser::loadPlaylist), atualiza o cache.
    // Em falha retorna false e preenche *error.
    bool reload(const std::string& id, std::string* error = nullptr);
    // Troca os canais em memória e grava cache/<id>.json (atômico). Não faz
    // download nem parse: a UI parseia em segundo plano e chama isto na thread de UI.
    bool saveChannels(const std::string& id, const std::vector<models::Channel>& channels);

    // Canais escondidos (hidden/<id>.json). Não apagam o cache: restaurar não baixa.
    // load, saveChannels e reload já filtram os escondidos da memória.
    bool hideChannels(const std::string& playlistId, const std::vector<std::string>& ids);
    bool restoreHidden(const std::string& playlistId);
    // Para checar de novo TODOS os canais, inclusive os escondidos. As três leem ou
    // gravam arquivo: chame uma vez por checagem, não a cada quadro.
    std::vector<models::Channel> allChannels(const std::string& playlistId) const;
    std::unordered_set<std::string> hiddenIds(const std::string& playlistId) const;
    // Troca o conjunto inteiro de escondidos numa gravação só e refaz a lista visível.
    // Ids que não estão mais na playlist são descartados.
    bool setHidden(const std::string& playlistId, const std::unordered_set<std::string>& ids);
    size_t hiddenCount(const std::string& playlistId) const;
    // Unix seconds da última checagem ("Checar playlist"); 0 = nunca.
    int64_t lastChecked(const std::string& playlistId) const;
    bool setLastChecked(const std::string& playlistId, int64_t unixSeconds);

    const std::string& dir() const { return m_dir; }

private:
    bool saveChannelCache(const std::string& id, const std::vector<models::Channel>& channels) const;

    std::string m_dir;
    std::vector<models::Playlist> m_playlists;
};

// Favorito: `id` é Channel::id (hash de playlistId + url); `channel` é o snapshot
// salvo no momento em que foi favoritado, para listar sem recarregar a playlist.
struct Favorite {
    std::string id;
    models::Channel channel;
};

class FavoritesStore {
public:
    explicit FavoritesStore(std::string dir = {});

    bool load();
    bool save() const;

    bool isFavorite(const std::string& channelId) const;
    // Favorita o canal (guarda snapshot) ou desfavorita. Salva. Retorna o novo estado.
    bool toggle(const models::Channel& channel);
    bool remove(const std::string& channelId);

    const std::vector<Favorite>& all() const { return m_items; }
    std::vector<std::string> ids() const; // ids dos favoritos, na ordem de inclusão
    const Favorite* find(const std::string& channelId) const;

private:
    std::string m_dir;
    std::vector<Favorite> m_items;
};

} // namespace dfiptv::storage
