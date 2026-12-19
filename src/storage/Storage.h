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

#include <string>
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

    const std::string& dir() const { return m_dir; }

private:
    bool saveChannelCache(const models::Playlist& p) const;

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
