#pragma once
// CAMADA: UI. Seção Favoritos: grade de cards dos canais marcados
// (storage::FavoritesStore), com abrir, multi-seleção e remover.

#include "ui/AppState.h"

#include <string>
#include <vector>

namespace dfiptv::ui {

class FavoritesView {
public:
    explicit FavoritesView(ViewContext& ctx) : m_ctx(ctx) {}
    // `wantPlayer` vira true se um canal foi aberto com o player vazio.
    void draw(bool& wantPlayer);

private:
    const models::Channel* resolve(const std::string& id) const;

    ViewContext& m_ctx;
    std::vector<std::string> m_selected;
};

} // namespace dfiptv::ui
