#include "ui/FavoritesView.h"
#include "ui/ChannelBrowser.h"
#include "ui/Theme.h"

#include <imgui.h>

#include <algorithm>

namespace dfiptv::ui {

// Canal atual da playlist carregada; se ela não estiver carregada, usa o snapshot salvo.
const models::Channel* FavoritesView::resolve(const std::string& id) const {
    if (const models::Channel* live = m_ctx.state.findChannel(id)) return live;
    if (const storage::Favorite* f = m_ctx.state.favorites.find(id)) return &f->channel;
    return nullptr;
}

void FavoritesView::draw(bool& wantPlayer) {
    const std::vector<std::string> ids = m_ctx.state.favorites.ids();   // cópia
    hint((std::to_string(ids.size()) + " favoritos").c_str());
    if (ids.empty()) {
        hint("Nenhum favorito ainda. Use \"Salvar\" em um card de canal.");
        return;
    }

    const std::size_t n = m_selected.size();
    const std::string label = n ? "Abrir selecionados (" + std::to_string(n) + ")" : std::string("Abrir selecionados");
    ImGui::SameLine();
    ImGui::BeginDisabled(n == 0);
    if (primaryButton(label.c_str())) {
        for (const auto& id : m_selected) {
            if (const models::Channel* ch = resolve(id)) {
                const bool wasEmpty = m_ctx.player.count() == 0;
                m_ctx.player.open(*ch);
                if (wasEmpty) wantPlayer = true;
            }
        }
    }
    ImGui::EndDisabled();
    if (n) {
        ImGui::SameLine();
        if (ghostButton("Limpar seleção")) m_selected.clear();
    }
    ImGui::Spacing();

    std::vector<const models::Channel*> items;
    items.reserve(ids.size());
    for (const auto& id : ids)
        if (const models::Channel* ch = resolve(id)) items.push_back(ch);

    std::string removeOut;
    drawChannelGrid(m_ctx, items, m_selected, true, removeOut, wantPlayer);

    // Alterações na lista só depois da grade.
    if (!removeOut.empty()) {
        m_ctx.state.favorites.remove(removeOut);
        m_selected.erase(std::remove(m_selected.begin(), m_selected.end(), removeOut), m_selected.end());
    }
}

} // namespace dfiptv::ui
