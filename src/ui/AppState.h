#pragma once
// CAMADA: UI. Estado compartilhado pelas telas (só thread de UI).
// Canais ficam em Playlist::channels (memória); o índice id -> canal é
// reconstruído sempre que a lista de canais muda (bumpChannels()).

#include "checker/ChannelChecker.h"
#include "core/I18n.h"
#include "models/Channel.h"
#include "models/Playlist.h"
#include "parser/M3uParser.h"
#include "player/MultiPlayer.h"
#include "storage/Storage.h"
#include "ui/Args.h"

#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace dfiptv {
class App;
}

namespace dfiptv::ui {

using i18n::tr;
using i18n::trf;
using i18n::msg;

// "Checar playlist": uma checagem por vez, e o aviso do último resultado.
struct CheckJob {
    checker::ChannelChecker         checker;
    bool                            active = false;
    std::string                     playlistId;          // a que está sendo (ou foi) checada
    double                          startedAt = 0.0;
    std::string                     message;             // aviso do fim, de i18n::msg ("" = nada)
    std::unordered_set<std::string> before;              // escondidos de antes, para Desfazer
    std::vector<std::string>        offline, online;     // resultado confirmado
    bool                            asking = false;      // quase tudo fora do ar: espera a decisão
    bool                            canUndo = false;
};

struct AppState {
    storage::PlaylistStore  playlists{argValue(L"--data-dir")};
    storage::FavoritesStore favorites{argValue(L"--data-dir")};
    bool        ready = false;                  // playlists já lidas do disco
    std::string activePlaylistId;               // "" = nenhuma
    std::set<std::string> loading;              // ids de playlists em carregamento
    std::map<std::string, std::string> errors;  // id -> erro da última carga, de i18n::msg
    std::string defaultUserAgent;               // Config; canais sem user-agent próprio
    CheckJob    check;
    uint64_t    version = 0;                    // muda quando canais ou playlists mudam

    void bumpChannels() {
        m_index.clear();
        m_info.clear();
        for (const auto& pl : playlists.all())
            for (const auto& ch : pl.channels) m_index.emplace(ch.id, &ch);
        ++version;
    }

    const models::Channel* findChannel(const std::string& id) const {
        auto it = m_index.find(id);
        return it == m_index.end() ? nullptr : it->second;
    }
    const models::Playlist* activePlaylist() const {
        for (const auto& pl : playlists.all())
            if (pl.id == activePlaylistId) return &pl;
        return nullptr;
    }

    // Dados que o storage lê do disco a cada chamada; guardados até algo mudar.
    struct Info {
        std::size_t hidden = 0;
        int64_t     checkedAt = 0;
        int64_t     updatedAt = 0;    // data do cache de canais; 0 = nunca baixada
    };
    const Info& info(const std::string& playlistId);

private:
    std::unordered_map<std::string, const models::Channel*> m_index;
    std::unordered_map<std::string, Info>                   m_info;
};

// Dependências das telas, todas de posse de MainView.
struct ViewContext {
    App&                 app;
    AppState&            state;
    player::MultiPlayer& player;
    bool                 goPlayer = false;    // pedido para ir à seção Player
    bool                 focusSearch = false; // Ctrl+F neste quadro
};

// Abre no player (com o user-agent padrão, se faltar). Com o player vazio, leva até ele.
void openChannel(ViewContext& ctx, const models::Channel& channel);

// Definidas em PlaylistPanel.cpp.
void reloadPlaylist(ViewContext& ctx, const std::string& id);
void startCheck(ViewContext& ctx, const std::string& id);
void pollCheck(ViewContext& ctx);        // uma vez por quadro
std::string loadError(const parser::ParseResult& result);   // guardar; mostrar com i18n::text
void drawCheckStrip(ViewContext& ctx, const std::string& playlistId);   // progresso e resultado

std::string formatAgo(int64_t unixSeconds);   // "há 5 min"

} // namespace dfiptv::ui
