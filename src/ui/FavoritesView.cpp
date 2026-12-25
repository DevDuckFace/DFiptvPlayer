#include "ui/FavoritesView.h"
#include "ui/ChannelBrowser.h"
#include "ui/Theme.h"
#include "core/Util.h"

#include <imgui.h>

#include <algorithm>

namespace dfiptv::ui {

const models::Channel* FavoritesView::resolve(const std::string& id) const {
    if (const models::Channel* live = m_ctx.state.findChannel(id)) return live;
    if (const storage::Favorite* f = m_ctx.state.favorites.find(id)) return &f->channel;
    return nullptr;
}

void FavoritesView::draw(bool& goPlaylists) {
    const std::vector<std::string> ids = m_ctx.state.favorites.ids();
    if (ids.empty()) {
        goPlaylists = emptyState(Icon::Following, tr("favorites.empty"),
                                 tr("favorites.empty_text"), tr("common.see_playlists"));
        return;
    }

    const std::string needle = util::trim(m_search);
    std::vector<const models::Channel*> items, chosen;
    for (const auto& id : ids)
        if (const models::Channel* ch = resolve(id); ch && (needle.empty() || util::icontains(ch->name, needle))) items.push_back(ch);

    const float right = ImGui::GetContentRegionAvail().x, searchW = std::min(S(320), right * 0.4f);
    const ImVec2 p = ImGui::GetCursorPos();
    title(tr("nav.favorites"));
    ImGui::SetCursorPos(ImVec2(p.x, p.y + S(30)));
    hint(trf("count.saved", ids.size()).c_str());
    ImGui::SetCursorPos(ImVec2(p.x + right - searchW, p.y));
    searchInput("##busca", m_search, sizeof(m_search), tr("favorites.search"), searchW, m_ctx.focusSearch);
    ImGui::SetCursorPos(ImVec2(p.x, p.y + S(64)));

    const ImVec2 area = ImGui::GetContentRegionAvail();
    const float bar = m_selected.empty() ? 0.0f : selectionBarHeight() + S(8);
    std::string removeId;
    ImGui::BeginChild("##grade", ImVec2(area.x, area.y - bar));
    if (items.empty()) {
        if (emptyState(Icon::Search, tr("favorites.none_found"), tr("favorites.none_found_text"), tr("common.clear_search"))) m_search[0] = '\0';
    } else {
        drawChannelGrid(m_ctx, items, m_selected, &removeId);
    }
    ImGui::EndChild();

    if (bar > 0.0f && !m_selected.empty()) {
        for (const auto& id : m_selected)
            if (const auto* c = resolve(id)) chosen.push_back(c);
        drawSelectionBar(m_ctx, chosen, m_selected, false);
    }
    // Só depois da grade: ela guarda ponteiros para os favoritos.
    if (!removeId.empty()) {
        m_ctx.state.favorites.remove(removeId);
        std::erase(m_selected, removeId);
    }
    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        if (!m_selected.empty()) m_selected.clear();
        else m_search[0] = '\0';
    }
}

} // namespace dfiptv::ui
