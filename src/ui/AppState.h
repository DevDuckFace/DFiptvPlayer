#pragma once
// CAMADA: UI. Estado compartilhado pelos painéis (só thread de UI).
// Canais ficam em Playlist::channels (memória); o índice id -> canal é
// reconstruído sempre que a lista de canais muda (bumpChannels()).

#include "models/Channel.h"
#include "models/Playlist.h"
#include "player/MultiPlayer.h"
#include "storage/Storage.h"

#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <unordered_map>

namespace dfiptv {
class App;
namespace player { class MultiPlayer; }
}

namespace dfiptv::ui {

struct AppState {
    storage::PlaylistStore  playlists;
    storage::FavoritesStore favorites;
    std::string activePlaylistId;               // "" = nenhuma
    std::set<std::string> loading;              // ids de playlists em carregamento
    std::map<std::string, std::string> errors;  // id -> erro da última carga
    uint64_t version = 0;                       // muda quando canais mudam

    void rebuildIndex() {
        m_index.clear();
        for (const auto& pl : playlists.all())
            for (const auto& ch : pl.channels) m_index.emplace(ch.id, &ch);
    }
    void bumpChannels() { rebuildIndex(); ++version; }

    const models::Channel* findChannel(const std::string& id) const {
        auto it = m_index.find(id);
        return it == m_index.end() ? nullptr : it->second;
    }
    const models::Playlist* activePlaylist() const {
        for (const auto& pl : playlists.all())
            if (pl.id == activePlaylistId) return &pl;
        return nullptr;
    }

private:
    std::unordered_map<std::string, const models::Channel*> m_index;
};

// Dependências dos painéis, todas de posse de MainView.
struct ViewContext {
    App&                 app;
    AppState&            state;
    player::MultiPlayer& player;
};

// Definidas em PlaylistPanel.cpp / ChannelBrowser.cpp.
void reloadPlaylist(ViewContext& ctx, const std::string& id);
void drawChannelLogo(const std::string& url, float size);
bool starButton(const char* id, bool filled, float size);

} // namespace dfiptv::ui
