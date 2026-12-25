#pragma once
// CAMADA: UI. Tela Favoritos: os canais salvos na mesma grade de cards da playlist.

#include "ui/AppState.h"

#include <string>
#include <vector>

namespace dfiptv::ui {

class FavoritesView {
public:
    explicit FavoritesView(ViewContext& ctx) : m_ctx(ctx) {}
    void draw(bool& goPlaylists);   // `goPlaylists`: pediu para ver as playlists

private:
    // Canal da playlist carregada ou, se ela não estiver, a cópia salva.
    const models::Channel* resolve(const std::string& id) const;

    ViewContext& m_ctx;
    char         m_search[128] = {};
    std::vector<std::string> m_selected;
};

} // namespace dfiptv::ui
