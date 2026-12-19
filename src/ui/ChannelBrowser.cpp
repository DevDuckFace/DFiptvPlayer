#include "ui/ChannelBrowser.h"
#include "ui/Theme.h"
#include "ui/TextureCache.h"
#include "ui/Thumbnails.h"
#include "core/Util.h"
#include "player/MultiPlayer.h"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <unordered_set>

namespace dfiptv::ui {

namespace {
constexpr float kMinCardW = 200.0f;
constexpr float kCardExtraH = 104.0f;    // nome (1 linha), checkbox, botões 22 px e margens
constexpr float kGroupsW = 220.0f;
constexpr const char* kSemGrupo = "Sem categoria";

bool isIn(const std::vector<std::string>& v, const std::string& id) {
    return std::find(v.begin(), v.end(), id) != v.end();
}
void toggleIn(std::vector<std::string>& v, const std::string& id) {
    auto it = std::find(v.begin(), v.end(), id);
    if (it == v.end()) v.push_back(id);
    else v.erase(it);
}

// Desenha a imagem preservando a proporção dentro do retângulo [a, b].
void drawFit(ImDrawList* dl, ImTextureID tex, int w, int h, ImVec2 a, ImVec2 b) {
    const float s = std::min((b.x - a.x) / w, (b.y - a.y) / h);
    const float dw = w * s, dh = h * s;
    const ImVec2 c((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f);
    dl->AddImage(tex, ImVec2(c.x - dw * 0.5f, c.y - dh * 0.5f), ImVec2(c.x + dw * 0.5f, c.y + dh * 0.5f));
}
} // namespace

// Logo centralizado num quadrado; placeholder enquanto não há imagem.
void drawChannelLogo(const std::string& url, float size) {
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(size, size));
    ImDrawList* dl = ImGui::GetWindowDrawList();
    int w = 0, h = 0;
    ImTextureID tex = url.empty() ? ImTextureID{} : TextureCache::get().texture(url, &w, &h);
    if (tex && w > 0 && h > 0) drawFit(dl, tex, w, h, p, ImVec2(p.x + size, p.y + size));
    else dl->AddRectFilled(p, ImVec2(p.x + size, p.y + size), col::kCard, 4.0f);
}

// Estrela desenhada (sem depender de glifos da fonte). Retorna true no clique.
bool starButton(const char* id, bool filled, float size) {
    ImGui::PushID(id);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton("star", ImVec2(size, size));
    const bool hovered = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 c(p.x + size * 0.5f, p.y + size * 0.5f);
    const float R = size * 0.5f * 0.92f, r = R * 0.45f;
    ImVec2 pts[10];
    for (int i = 0; i < 10; ++i) {
        const float a = -3.14159265358979f * 0.5f + i * 3.14159265358979f / 5.0f;
        const float rad = (i % 2 == 0) ? R : r;
        pts[i] = ImVec2(c.x + std::cos(a) * rad, c.y + std::sin(a) * rad);
    }
    if (filled) dl->AddConvexPolyFilled(pts, 10, col::kWarn);
    else dl->AddPolyline(pts, 10, hovered ? col::kText : col::kTextDim, ImDrawFlags_Closed, 1.5f);
    ImGui::PopID();
    return clicked;
}

void drawChannelGrid(ViewContext& ctx, const std::vector<const models::Channel*>& items,
                     std::vector<std::string>& selected, bool showRemove,
                     std::string& removeOut, bool& wantPlayer) {
    if (items.empty()) {
        hint("Nenhum canal.");
        return;
    }
    const ImGuiStyle& style = ImGui::GetStyle();
    const float spacing = style.ItemSpacing.x;
    const float avail = ImGui::GetContentRegionAvail().x;
    const int cols = std::max(1, static_cast<int>((avail + spacing) / (kMinCardW + spacing)));
    const float cw = (avail - (cols - 1) * spacing) / cols;
    const float chH = cw * 9.0f / 16.0f + kCardExtraH;
    const int n = static_cast<int>(items.size());
    const int rows = (n + cols - 1) / cols;

    // Abrir: se o player estava vazio, o chamador leva o usuário para a seção Player.
    auto openChannel = [&](const models::Channel& c) {
        const bool wasEmpty = ctx.player.count() == 0;
        ctx.player.open(c);
        if (wasEmpty) wantPlayer = true;
    };

    // Ids desenhados neste quadro. Os que saíram da tela têm a miniatura cancelada.
    static std::unordered_set<std::string> s_lastDrawn;
    std::unordered_set<std::string> drawnNow;
    int maxIdx = -1;                                   // último índice desenhado (para a pré-busca)

    ImGuiListClipper clip;
    clip.Begin(rows, chH + style.ItemSpacing.y);
    while (clip.Step()) {
        for (int r = clip.DisplayStart; r < clip.DisplayEnd; ++r) {
            for (int c = 0; c < cols; ++c) {
                const int i = r * cols + c;
                if (i >= n) break;
                if (c > 0) ImGui::SameLine();
                const models::Channel& ch = *items[static_cast<std::size_t>(i)];
                ImGui::PushID(ch.id.c_str());
                drawnNow.insert(ch.id);
                maxIdx = std::max(maxIdx, i);
                const bool sel = isIn(selected, ch.id);
                const bool fav = ctx.state.favorites.isFavorite(ch.id);

                ImGui::BeginChild("##card", ImVec2(cw, chH), ImGuiChildFlags_Borders,
                                  ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
                const float pad = 6.0f;
                const float tw = cw - pad * 2.0f - 2.0f;
                const float th = tw * 9.0f / 16.0f;
                ImDrawList* dl = ImGui::GetWindowDrawList();
                const ImVec2 a(ImGui::GetWindowPos().x + pad + 1.0f, ImGui::GetWindowPos().y + pad + 1.0f);
                const ImVec2 b(a.x + tw, a.y + th);
                dl->AddRectFilled(a, b, col::kPanel, 4.0f);

                // Miniatura (fila da sessão VLC) > logo > ícone de rádio / nome.
                const ThumbInfo ti = Thumbnails::get().request(ch);
                ImTextureID tex = ImTextureID{};
                int tw0 = 0, th0 = 0;
                if (ti.state == ThumbState::Ready)
                    tex = TextureCache::get().textureFromFile(ti.path, &tw0, &th0);
                if (!tex && !ch.logo.empty())
                    tex = TextureCache::get().texture(ch.logo, &tw0, &th0);
                if (tex && tw0 > 0 && th0 > 0) {
                    drawFit(dl, tex, tw0, th0, a, b);
                } else if (ch.type == models::ChannelType::Radio) {
                    drawIcon(dl, Icon::Volume, ImVec2((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f), th * 0.5f, col::kTextDim);
                } else {
                    ImGui::SetCursorScreenPos(ImVec2(a.x + 6.0f, (a.y + b.y) * 0.5f - 8.0f));
                    textEllipsis(ch.name.c_str(), tw - 12.0f);
                }
                if (ti.state == ThumbState::Pending || ti.state == ThumbState::Running) {
                    ImGui::SetCursorScreenPos(ImVec2((a.x + b.x) * 0.5f - 8.0f, (a.y + b.y) * 0.5f - 8.0f));
                    spinner(8.0f, 2.0f);
                }

                ImGui::SetCursorPos(ImVec2(pad, pad + th + 6.0f));
                textEllipsis(ch.name.c_str(), tw);
                ImGui::SetCursorPosX(pad);
                bool s = sel;
                if (ImGui::Checkbox("Selecionar", &s)) toggleIn(selected, ch.id);

                // Botões baixos (22 px) e lado a lado: cada um com metade da largura do card.
                ImGui::SetCursorPosX(pad);
                const float bw = (tw - 4.0f) * 0.5f;
                const float bh = 22.0f;
                ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(4.0f, 2.0f));
                if (primaryButton("Abrir", bw, bh)) openChannel(ch);
                ImGui::SameLine(0.0f, 4.0f);
                if (showRemove) {
                    if (dangerButton("Remover", bw, bh)) removeOut = ch.id;
                } else {
                    if (ghostButton(fav ? "Salvo" : "Salvar", bw, bh)) {
                        ctx.state.favorites.toggle(ch);
                    }
                }
                ImGui::PopStyleVar();
                // Duplo clique no card abre o canal.
                if (ImGui::IsWindowHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
                    openChannel(ch);
                ImGui::EndChild();
                ImGui::PopID();
            }
        }
    }

    // Pré-busca: as próximas duas linhas de cards entram na fila com prioridade baixa.
    for (int j = maxIdx + 1; j < n && j <= maxIdx + 2 * cols; ++j)
        Thumbnails::get().request(*items[static_cast<std::size_t>(j)], true);
    for (const auto& id : s_lastDrawn)
        if (drawnNow.count(id) == 0) Thumbnails::get().cancel(id);
    s_lastDrawn.swap(drawnNow);

    // Modo de teste (--auto-scroll): rola a grade sozinha para exercitar o clipper.
    if (g_debugAutoScroll) {
        const float maxY = ImGui::GetScrollMaxY();
        if (maxY > 1.0f) ImGui::SetScrollY(std::fmod(static_cast<float>(ImGui::GetTime()) * 600.0f, maxY));
    }
}

void ChannelBrowser::draw(bool& back, bool& wantPlayer) {
    const models::Playlist* pl = m_ctx.state.activePlaylist();
    if (!pl) {
        back = true;
        return;
    }
    if (m_builtPlaylist != pl->id) {
        // Filtro padrão = tipo da playlist (TV ou Rádio).
        m_typeFilter = pl->type == models::ChannelType::Radio ? 2 : 1;
        m_allGroups = true;
        m_group.clear();
        m_dirty = true;
    }
    if (m_dirty || m_builtVersion != m_ctx.state.version || m_builtPlaylist != pl->id) rebuild();

    if (ghostButton("< Playlists")) back = true;
    ImGui::SameLine();
    hint(pl->name.c_str());
    drawToolbar(wantPlayer);
    ImGui::Spacing();

    const ImVec2 area = ImGui::GetContentRegionAvail();
    ImGui::BeginChild("##categorias", ImVec2(kGroupsW, area.y), ImGuiChildFlags_Borders);
    drawGroups();
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginChild("##grade", ImVec2(std::max(200.0f, area.x - kGroupsW - ImGui::GetStyle().ItemSpacing.x), area.y));
    std::string removeOut;
    drawChannelGrid(m_ctx, m_filtered, m_selected, false, removeOut, wantPlayer);
    ImGui::EndChild();
}

void ChannelBrowser::rebuild() {
    m_groups.clear();
    m_filtered.clear();
    m_totalCount = 0;
    m_dirty = false;
    m_builtVersion = m_ctx.state.version;

    const models::Playlist* pl = m_ctx.state.activePlaylist();
    m_builtPlaylist = pl ? pl->id : std::string();
    if (!pl) return;

    const std::string needle = m_search;
    std::map<std::string, std::size_t> counts;
    for (const auto& ch : pl->channels) {
        if (m_typeFilter == 1 && ch.type != models::ChannelType::Tv) continue;
        if (m_typeFilter == 2 && ch.type != models::ChannelType::Radio) continue;
        ++m_totalCount;
        const std::string g = ch.group.empty() ? kSemGrupo : ch.group;
        ++counts[g];
        if (!m_allGroups && g != m_group) continue;
        if (!needle.empty() && !util::icontains(ch.name, needle)) continue;
        m_filtered.push_back(&ch);
    }
    for (const auto& [name, count] : counts) m_groups.push_back({name, count});

    if (!m_allGroups && counts.find(m_group) == counts.end()) {
        m_allGroups = true;
        m_group.clear();
        rebuild();
    }
}

void ChannelBrowser::drawToolbar(bool& wantPlayer) {
    if (inputText("##busca", m_search, sizeof(m_search), "Buscar canal...", 260.0f)) m_dirty = true;
    ImGui::SameLine();
    if (ImGui::RadioButton("Todos", &m_typeFilter, 0)) m_dirty = true;
    ImGui::SameLine();
    if (ImGui::RadioButton("TV", &m_typeFilter, 1)) m_dirty = true;
    ImGui::SameLine();
    if (ImGui::RadioButton("Rádio", &m_typeFilter, 2)) m_dirty = true;

    const std::size_t n = m_selected.size();
    const std::string label = n ? "Abrir selecionados (" + std::to_string(n) + ")" : std::string("Abrir selecionados");
    ImGui::SameLine();
    ImGui::BeginDisabled(n == 0);
    if (primaryButton(label.c_str())) {
        for (const auto& id : m_selected) {
            if (const models::Channel* ch = m_ctx.state.findChannel(id)) {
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
    ImGui::SameLine();
    if (ghostButton("Atualizar miniaturas")) {
        // Primeiros 300 visíveis (evita enfileirar a lista inteira de uma vez).
        std::vector<models::Channel> visible;
        for (std::size_t i = 0; i < m_filtered.size() && i < 300; ++i) visible.push_back(*m_filtered[i]);
        Thumbnails::get().refresh(visible);
    }

    const std::string info = std::to_string(m_filtered.size()) + " de " + std::to_string(m_totalCount) + " canais";
    hint(info.c_str());
}

void ChannelBrowser::drawGroups() {
    ImGui::PushID("grupos");
    const std::string todos = "Todos (" + std::to_string(m_totalCount) + ")";
    if (ImGui::Selectable(todos.c_str(), m_allGroups)) {
        m_allGroups = true;
        m_group.clear();
        m_dirty = true;
    }
    for (std::size_t i = 0; i < m_groups.size(); ++i) {
        const GroupEntry& g = m_groups[i];
        ImGui::PushID(static_cast<int>(i));
        const std::string label = g.name + " (" + std::to_string(g.count) + ")";
        const bool sel = !m_allGroups && m_group == g.name;
        if (ImGui::Selectable(label.c_str(), sel)) {
            m_allGroups = false;
            m_group = g.name;
            m_dirty = true;
        }
        ImGui::PopID();
    }
    ImGui::PopID();
}

} // namespace dfiptv::ui
