#include "ui/ChannelBrowser.h"
#include "ui/Fonts.h"
#include "ui/TextureCache.h"
#include "ui/Theme.h"
#include "ui/Thumbnails.h"
#include "core/Util.h"

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cctype>
#include <cmath>

namespace dfiptv::ui {

namespace {

// Chave do grupo dos canais sem categoria; fica no fim da lista. O nome é traduzido ao desenhar.
constexpr const char* kNoGroup = "\xFF";

void toggleIn(std::vector<std::string>& v, const std::string& id) {
    auto it = std::find(v.begin(), v.end(), id);
    if (it == v.end()) v.push_back(id);
    else v.erase(it);
}

bool isQuality(const std::string& s) {   // 1080p, 720i, 576p
    if (s.size() < 4 || s.size() > 5 || (s.back() != 'p' && s.back() != 'i')) return false;
    return std::all_of(s.begin(), s.end() - 1, [](unsigned char c) { return std::isdigit(c) != 0; });
}

// Brilho que atravessa a miniatura enquanto ela não chega.
void drawShimmer(ImDrawList* dl, ImVec2 a, ImVec2 b) {
    const float w = b.x - a.x, band = w * 0.45f;
    const float t = static_cast<float>(std::fmod(ImGui::GetTime() * 0.55, 1.0));
    const float x = a.x - band + (w + band * 2) * t;
    const ImU32 on = IM_COL32(255, 255, 255, 16), off = IM_COL32(255, 255, 255, 0);
    dl->PushClipRect(ImVec2(a.x + S(4), a.y), ImVec2(b.x - S(4), b.y), true);
    dl->AddRectFilledMultiColor(ImVec2(x - band, a.y), ImVec2(x, b.y), off, on, on, off);
    dl->AddRectFilledMultiColor(ImVec2(x, a.y), ImVec2(x + band, b.y), on, off, off, on);
    dl->PopClipRect();
}

// Miniatura do canal: logo contido sobre fundo neutro que esmaece para a imagem ao vivo.
// Até duas iniciais, só para nomes que começam com letra latina ou número. Nos
// outros devolve "", e o card mostra o ícone: "ช่อง 7" viraria só "7".
std::string initials(const std::string& name) {
    std::string out;
    int count = 0;
    bool start = true, first = true;
    for (const char *p = name.data(), *end = p + name.size(); p < end && count < 2;) {
        unsigned int c = 0;
        p += ImTextCharFromUtf8(&c, p, end);
        const bool ascii = c < 0x80;
        const bool letter = ascii ? std::isalnum(static_cast<int>(c)) != 0 : c >= 0xC0 && c <= 0x24F && c != 0xD7 && c != 0xF7;
        if (letter) {
            if (start) {
                if (ascii) c = static_cast<unsigned int>(std::toupper(static_cast<int>(c)));
                else if (c >= 0xE0 && c <= 0xFE) c -= 0x20;
                char utf8[5];
                out += ImTextCharToUtf8(utf8, c);
                ++count;
            }
            start = first = false;
        } else if (!ascii && first) {
            return {};
        } else if (c == ' ' || c == '-') {
            start = true;
        }
    }
    return out;
}

void drawThumb(ImDrawList* dl, const models::Channel& ch, const std::string& name, ImVec2 a, ImVec2 b) {
    static std::unordered_map<std::string, double> s_since;   // quando a imagem apareceu
    const float round = S(10);
    const ThumbInfo info = Thumbnails::get().request(ch);

    int w = 0, h = 0;
    ImTextureID shot = info.state == ThumbState::Ready ? TextureCache::get().textureFromFileAsync(info.path, &w, &h) : ImTextureID{};
    float fade = 0.0f;
    if (shot) {
        auto [it, fresh] = s_since.emplace(ch.id, ImGui::GetTime());
        (void)fresh;
        fade = std::min(1.0f, static_cast<float>((ImGui::GetTime() - it->second) / 0.25));
    } else {
        s_since.erase(ch.id);
    }

    dl->AddRectFilled(a, b, col::kThumb, round, ImDrawFlags_RoundCornersTop);
    if (fade < 1.0f) {
        const ImVec2 c((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f);
        int lw = 0, lh = 0;
        const ImTextureID logo = ch.logo.empty() ? ImTextureID{} : TextureCache::get().texture(ch.logo, &lw, &lh);
        if (logo && lw > 0 && lh > 0) {
            const float k = std::min((b.x - a.x) * 0.58f / lw, (b.y - a.y) * 0.56f / lh);
            const ImVec2 half(lw * k * 0.5f, lh * k * 0.5f);
            dl->AddImage(logo, ImVec2(c.x - half.x, c.y - half.y), ImVec2(c.x + half.x, c.y + half.y));
        } else if (ch.type == models::ChannelType::Radio) {
            drawIcon(dl, Icon::Radio, c, S(34), col::kTextDim);
        } else {
            const std::string ini = initials(name);   // sem logo
            if (ini.empty()) drawIcon(dl, Icon::Watching, c, S(30), col::kTextDim);
            else {
                ImFont* f = fonts().large;
                const float tw = f->CalcTextSizeA(f->FontSize, FLT_MAX, 0, ini.c_str()).x;
                dl->AddText(f, f->FontSize, ImVec2(std::floor(c.x - tw * 0.5f), std::floor(c.y - f->FontSize * 0.5f)), col::kTextDim, ini.c_str());
            }
        }
        if (info.state == ThumbState::Pending || info.state == ThumbState::Running) drawShimmer(dl, a, b);
    }
    if (shot && w > 0 && h > 0) {
        // Preenche o 16:9 cortando a sobra.
        ImVec2 u0(0, 0), u1(1, 1);
        const float want = (b.x - a.x) / (b.y - a.y), have = static_cast<float>(w) / h;
        if (have > want) { const float m = (1 - want / have) * 0.5f; u0.x = m; u1.x = 1 - m; }
        else             { const float m = (1 - have / want) * 0.5f; u0.y = m; u1.y = 1 - m; }
        dl->AddImageRounded(shot, a, b, u0, u1, IM_COL32(255, 255, 255, static_cast<int>(fade * 255)), round, ImDrawFlags_RoundCornersTop);
    }
}

} // namespace

ChannelLabel splitChannelName(const std::string& raw) {
    ChannelLabel out;
    std::string s = raw;
    for (std::size_t p = 0; (p = s.find('(', p)) != std::string::npos;) {
        const std::size_t e = s.find(')', p);
        if (e == std::string::npos) break;
        const std::string in = s.substr(p + 1, e - p - 1);
        if (isQuality(in)) { out.quality = in; s.erase(p, e - p + 1); }
        else p = e;
    }
    for (std::size_t p = 0; (p = s.find('[', p)) != std::string::npos;) {
        const std::size_t e = s.find(']', p);
        if (e == std::string::npos) break;
        const std::string in = util::lower(s.substr(p + 1, e - p - 1));
        const char* note = in == "geo-blocked" ? tr("channel.geo") : in == "not 24/7" ? tr("channel.not247") : nullptr;
        if (note) { out.note = note; s.erase(p, e - p + 1); }
        else p = e;
    }
    s = util::trim(s);
    for (std::size_t p; (p = s.find("  ")) != std::string::npos;) s.erase(p, 1);
    out.name = s.empty() ? raw : s;
    return out;
}

std::vector<std::string> channelCategories(const models::Channel& ch) {
    std::vector<std::string> out;
    for (const auto& part : util::split(ch.group, ';')) {
        std::string t = util::trim(part);
        if (!t.empty() && std::find(out.begin(), out.end(), t) == out.end()) out.push_back(std::move(t));
    }
    return out;
}

// ---------------------------------------------------------------------------
// Grade
// ---------------------------------------------------------------------------
void drawChannelGrid(ViewContext& ctx, const std::vector<const models::Channel*>& items,
                     std::vector<std::string>& selected, std::string* removeOut) {
    const float gap = S(12), pad = S(10), btnH = S(30);
    const float avail = ImGui::GetContentRegionAvail().x - S(4);
    const int   cols = std::max(1, static_cast<int>((avail + gap) / (S(184) + gap)));
    const float cw = std::floor((avail - (cols - 1) * gap) / cols);
    const float th = std::floor(cw * 9.0f / 16.0f);
    const float ch = th + S(8) + S(22) + S(20) + S(8) + btnH + pad;
    const int   n = static_cast<int>(items.size()), rows = (n + cols - 1) / cols;

    const std::unordered_set<std::string> chosen(selected.begin(), selected.end());
    const std::vector<std::string> openList = ctx.player.openIds();
    const std::unordered_set<std::string> open(openList.begin(), openList.end());

    static std::unordered_set<std::string> s_lastDrawn;
    std::unordered_set<std::string> drawn;
    int last = -1;

    // AllowWhenBlocked: sem isso a caixa de seleção sumiria enquanto o botão do mouse
    // está apertado nela, e o clique se perderia.
    const bool windowHovered = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
    const float rowH = ch + gap;
    ImGuiListClipper clip;
    clip.Begin(rows, rowH);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
    while (clip.Step()) {
        for (int i = clip.DisplayStart * cols; i < std::min(n, clip.DisplayEnd * cols); ++i) {
            const int c = i % cols;
            const ImVec2 row = ImGui::GetCursorScreenPos();
            const models::Channel& chan = *items[static_cast<std::size_t>(i)];
            const ChannelLabel label = splitChannelName(chan.name);
            const ImVec2 a(row.x + c * (cw + gap), row.y), b(a.x + cw, a.y + ch);
            const ImVec2 tb(b.x, a.y + th);
            const bool sel = chosen.count(chan.id) > 0, playing = open.count(chan.id) > 0;
            const bool fav = ctx.state.favorites.isFavorite(chan.id);
            const bool hovered = windowHovered && ImGui::IsMouseHoveringRect(a, b);
            drawn.insert(chan.id);
            last = std::max(last, i);

            ImGui::PushID(i);
            ImDrawList* dl = ImGui::GetWindowDrawList();
            const float lift = animate(ImGui::GetID("card"), hovered);
            dl->AddRectFilled(a, b, mixColor(col::kCard, IM_COL32(34, 43, 60, 255), lift), S(10));
            drawThumb(dl, chan, label.name, a, tb);

            // A miniatura inteira responde ao mouse: duplo clique abre; com seleção
            // ativa, um clique marca ou desmarca.
            ImGui::SetCursorScreenPos(a);
            ImGui::SetNextItemAllowOverlap();
            const bool click = ImGui::InvisibleButton("thumb", ImVec2(cw, th));
            const bool dbl = ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
            if (click && !selected.empty()) toggleIn(selected, chan.id);
            else if (dbl && selected.empty()) openChannel(ctx, chan);

            // Caixa de seleção no canto, com o mouse em cima ou durante uma seleção.
            if (hovered || sel || !selected.empty()) {
                const float bs = S(24);
                const ImVec2 q(a.x + S(8), a.y + S(8));
                ImGui::SetCursorScreenPos(q);
                if (ImGui::InvisibleButton("sel", ImVec2(bs, bs))) toggleIn(selected, chan.id);
                const bool over = ImGui::IsItemHovered();
                const ImVec2 q1(q.x + bs, q.y + bs);
                dl->AddRectFilled(q, q1, sel ? col::kAccent : IM_COL32(10, 13, 18, over ? 220 : 170), S(6));
                dl->AddRect(q, q1, sel ? col::kAccentHover : IM_COL32(255, 255, 255, over ? 255 : 170), S(6), 0, std::max(1.0f, S(1.4f)));
                if (sel) drawIcon(dl, Icon::Check, ImVec2((q.x + q1.x) * 0.5f, (q.y + q1.y) * 0.5f), S(14), IM_COL32_WHITE);
                if (over) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            }
            if (!label.quality.empty())
                drawPill(dl, ImVec2(tb.x - S(8), a.y + S(8)), label.quality.c_str(), IM_COL32(10, 13, 18, 200), col::kText, true);
            if (playing)
                drawPill(dl, ImVec2(a.x + S(8), tb.y - S(30)), tr("channel.playing"), col::kAccent, IM_COL32_WHITE);

            // Nome (dica com o completo) e categoria ou aviso.
            const float tx = a.x + pad, tw = cw - pad * 2;
            float y = tb.y + S(8);
            const bool cut = drawTextFit(dl, fonts().regular, ImVec2(tx, y - S(1)), tw, col::kText, label.name.c_str());
            if ((cut || label.name != chan.name) && windowHovered &&
                ImGui::IsMouseHoveringRect(ImVec2(tx, y), ImVec2(tx + tw, y + S(20))))
                tooltip(chan.name.c_str());
            y += S(22);
            std::string support = label.note.empty() ? util::join(channelCategories(chan), ", ") : label.note;
            if (support.empty()) support = tr("channel.no_category");
            drawTextFit(dl, fonts().small_, ImVec2(tx, y), tw, label.note.empty() ? col::kTextDim : col::kWarn, support.c_str());
            y += S(20) + S(8);

            const float bw = std::floor((tw - S(8)) * 0.5f);
            ImGui::SetCursorScreenPos(ImVec2(tx, y));
            if (button(tr(playing ? "common.watch" : "common.open"), ButtonStyle::Primary, bw, btnH)) {
                if (playing) { ctx.player.select(chan.id); ctx.goPlayer = true; }
                else openChannel(ctx, chan);
            }
            ImGui::SetCursorScreenPos(ImVec2(tx + tw - bw, y));
            if (removeOut) {
                if (button(tr("common.remove"), ButtonStyle::Secondary, bw, btnH, Icon::None, tr("channel.unsave_tip"))) *removeOut = chan.id;
            } else if (button(tr(fav ? "common.saved" : "common.save"), ButtonStyle::Secondary, bw, btnH, fav ? Icon::Check : Icon::None,
                              tr(fav ? "channel.unsave_tip" : "channel.save_tip"))) {
                ctx.state.favorites.toggle(chan);
            }

            if (sel) dl->AddRect(a, b, col::kAccentHover, S(10), 0, S(2));
            else dl->AddRect(a, b, mixColor(col::kBorder, col::kOutline, lift), S(10));
            ImGui::PopID();

            // Fecha a linha: o cursor volta ao começo e avança a altura toda.
            ImGui::SetCursorScreenPos(row);
            if (c == cols - 1 || i == n - 1) ImGui::Dummy(ImVec2(avail, rowH));
        }
    }
    ImGui::PopStyleVar();

    // As duas linhas seguintes entram no fim da fila; quem saiu da tela é cancelado.
    for (int j = last + 1; j < n && j <= last + 2 * cols; ++j) {
        const models::Channel& c = *items[static_cast<std::size_t>(j)];
        Thumbnails::get().request(c, true);
        drawn.insert(c.id);
    }
    for (const auto& id : s_lastDrawn)
        if (!drawn.count(id)) Thumbnails::get().cancel(id);
    s_lastDrawn.swap(drawn);

    if (g_debugAutoScroll && ImGui::GetScrollMaxY() > 1.0f)
        ImGui::SetScrollY(static_cast<float>(std::fmod(ImGui::GetTime() * 600.0, ImGui::GetScrollMaxY())));
}

float selectionBarHeight() { return S(56); }

void drawSelectionBar(ViewContext& ctx, const std::vector<const models::Channel*>& chosen,
                      std::vector<std::string>& selected, bool canSave) {
    beginPanel("##selecao", ImVec2(0, selectionBarHeight()), S(11));
    const ImVec2 p = ImGui::GetCursorPos();
    const float right = ImGui::GetContentRegionAvail().x;
    ImGui::SetCursorPos(ImVec2(p.x + S(4), p.y + (S(34) - ImGui::GetFontSize()) * 0.5f));
    ImGui::TextUnformatted(trf("count.selected", selected.size()).c_str());

    const float clearW = buttonWidth(tr("selection.clear")), saveW = buttonWidth(tr("common.save")), openW = buttonWidth(tr("common.open"));
    float x = p.x + right - openW;
    ImGui::SetCursorPos(ImVec2(x, p.y));
    if (button(tr("common.open"), ButtonStyle::Primary, openW)) {
        for (const auto* c : chosen) openChannel(ctx, *c);
        selected.clear();
    }
    if (canSave) {
        x -= saveW + S(8);
        ImGui::SetCursorPos(ImVec2(x, p.y));
        if (button(tr("common.save"), ButtonStyle::Secondary, saveW)) {
            for (const auto* c : chosen)
                if (!ctx.state.favorites.isFavorite(c->id)) ctx.state.favorites.toggle(*c);
            selected.clear();
        }
    }
    x -= clearW + S(8);
    ImGui::SetCursorPos(ImVec2(x, p.y));
    if (button(tr("selection.clear"), ButtonStyle::Quiet, clearW)) selected.clear();
    endPanel();
}

// ---------------------------------------------------------------------------
// Tela da playlist
// ---------------------------------------------------------------------------
void ChannelBrowser::draw(bool& back) {
    const models::Playlist* pl = m_ctx.state.activePlaylist();
    if (!pl) { back = true; return; }
    if (m_builtPlaylist != pl->id) {
        // Filtro padrão = tipo da playlist; se não houver nenhum desse tipo, mostra tudo.
        const auto want = pl->type;
        const bool any = std::any_of(pl->channels.begin(), pl->channels.end(), [&](const auto& c) { return c.type == want; });
        m_type = !any ? 0 : want == models::ChannelType::Radio ? 2 : 1;
        m_group.clear();
        m_selected.clear();
        m_search[0] = m_groupSearch[0] = '\0';
        m_dirty = true;
    }
    if (m_dirty || m_builtVersion != m_ctx.state.version || m_builtPlaylist != pl->id) rebuild();

    drawHeader(*pl, back);
    drawCheckStrip(m_ctx, pl->id);
    // Desfazer, dentro da faixa acima, troca os canais: refaz antes de desenhar.
    if (m_builtVersion != m_ctx.state.version) rebuild();
    pl = m_ctx.state.activePlaylist();
    if (!pl) { back = true; return; }

    if (pl->channels.empty()) {
        if (m_ctx.state.loading.count(pl->id)) {
            emptyState(Icon::List, tr("browser.downloading"), tr("browser.downloading_text"));
        } else if (auto e = m_ctx.state.errors.find(pl->id); e != m_ctx.state.errors.end()) {
            if (emptyState(Icon::Reload, tr("browser.download_failed"), i18n::text(e->second).c_str(), tr("common.retry")))
                reloadPlaylist(m_ctx, pl->id);
        } else if (m_ctx.state.info(pl->id).hidden) {
            emptyState(Icon::List, tr("browser.all_hidden"), tr("browser.all_hidden_text"));
        } else if (emptyState(Icon::List, tr("browser.no_channels"), tr("browser.no_channels_text"), tr("playlists.menu_update"))) {
            reloadPlaylist(m_ctx, pl->id);
        }
        return;
    }

    const ImVec2 area = ImGui::GetContentRegionAvail();
    const float groupsW = std::min(S(208), area.x * 0.3f);
    beginPanel("##categorias", ImVec2(groupsW, area.y), S(8));
    drawGroups();
    endPanel();
    ImGui::SameLine(0, S(16));

    ImGui::BeginGroup();
    const float bar = m_selected.empty() ? 0.0f : selectionBarHeight() + S(8);
    ImGui::BeginChild("##grade", ImVec2(area.x - groupsW - S(16), area.y - bar));
    if (m_scrollTop) { ImGui::SetScrollY(0); m_scrollTop = false; }
    if (m_filtered.empty()) {
        if (emptyState(Icon::Search, tr("browser.none_found"), tr("browser.none_found_text"), tr("browser.clear_filters"))) {
            m_search[0] = '\0';
            m_group.clear();
            m_type = 0;
            m_dirty = true;
        }
    } else {
        drawChannelGrid(m_ctx, m_filtered, m_selected, nullptr);
    }
    ImGui::EndChild();
    if (bar > 0.0f && !m_selected.empty()) {
        std::vector<const models::Channel*> chosen;
        for (const auto& id : m_selected)
            if (const auto* c = m_ctx.state.findChannel(id)) chosen.push_back(c);
        drawSelectionBar(m_ctx, chosen, m_selected, true);
    }
    ImGui::EndGroup();

    // Esc: limpa a seleção, depois a busca, depois volta.
    const bool popup = ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
    if (!popup && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        if (!m_selected.empty()) m_selected.clear();
        else if (m_escUsed || m_search[0]) { m_search[0] = '\0'; m_dirty = true; }
        else back = true;
    }
}

void ChannelBrowser::selectFirst(int n) {
    if (m_filtered.empty() || !m_selected.empty()) return;
    for (int i = 0; i < n && i < static_cast<int>(m_filtered.size()); ++i) m_selected.push_back(m_filtered[static_cast<std::size_t>(i)]->id);
}

void ChannelBrowser::rebuild() {
    m_groups.clear();
    m_filtered.clear();
    m_total = 0;
    m_dirty = false;
    m_builtVersion = m_ctx.state.version;
    const models::Playlist* pl = m_ctx.state.activePlaylist();
    m_builtPlaylist = pl ? pl->id : std::string();
    if (!pl) return;
    // Canais que saíram da lista saem também da seleção.
    std::erase_if(m_selected, [&](const std::string& id) { return !m_ctx.state.findChannel(id); });

    // Agrupa sem diferenciar maiúsculas; mostra a primeira grafia encontrada.
    std::map<std::string, Group> groups;
    const std::string needle = util::trim(m_search);
    for (const auto& ch : pl->channels) {
        if (m_type == 1 && ch.type != models::ChannelType::Tv) continue;
        if (m_type == 2 && ch.type != models::ChannelType::Radio) continue;
        ++m_total;
        bool inGroup = m_group.empty();
        std::vector<std::string> categories = channelCategories(ch);
        if (categories.empty()) categories.push_back(kNoGroup);
        for (const auto& c : categories) {
            const std::string key = util::lower(c);
            Group& g = groups.try_emplace(key, Group{key, c, 0}).first->second;
            ++g.count;
            inGroup |= key == m_group;
        }
        if (inGroup && (needle.empty() || util::icontains(ch.name, needle))) m_filtered.push_back(&ch);
    }
    for (auto& [key, g] : groups) m_groups.push_back(std::move(g));
    if (!m_group.empty() && !groups.count(m_group)) {   // sumiu ao atualizar ou filtrar
        m_group.clear();
        rebuild();
    }
}

void ChannelBrowser::drawHeader(const models::Playlist& pl, bool& back) {
    const AppState::Info info = m_ctx.state.info(pl.id);
    const float right = ImGui::GetContentRegionAvail().x, h = S(34);
    const ImVec2 p = ImGui::GetCursorPos();

    // Linha 1: voltar, nome e as ações da playlist.
    const bool checking = m_ctx.state.check.active;
    const float checkW = buttonWidth(tr("browser.check")), thumbsW = buttonWidth(tr("browser.refresh_thumbs"));
    if (iconButton("voltar", Icon::ChevronLeft, h, h, tr("browser.back"))) back = true;
    ImGui::SetCursorPos(ImVec2(p.x + h + S(8), p.y + (h - fonts().large->FontSize) * 0.5f - S(1)));
    ImGui::PushFont(fonts().large);
    textEllipsis(pl.name.c_str(), std::max(S(60), right - h - checkW - thumbsW - S(40)));
    ImGui::PopFont();
    ImGui::SetCursorPos(ImVec2(p.x + right - checkW - thumbsW - S(8), p.y));
    if (button(tr("browser.refresh_thumbs"), ButtonStyle::Quiet, thumbsW, h, Icon::None, tr("browser.refresh_thumbs_tip"))) {
        std::vector<models::Channel> first;
        for (std::size_t i = 0; i < m_filtered.size() && i < 60; ++i) first.push_back(*m_filtered[i]);
        Thumbnails::get().refresh(first);
    }
    ImGui::SetCursorPos(ImVec2(p.x + right - checkW, p.y));
    ImGui::BeginDisabled(checking || (pl.channels.empty() && !info.hidden) || m_ctx.state.loading.count(pl.id));
    if (button(tr("browser.check"), ButtonStyle::Secondary, checkW, h, Icon::None, tr("browser.check_tip")))
        startCheck(m_ctx, pl.id);
    ImGui::EndDisabled();

    // Linha 2: busca, tipo e quantidade.
    const float y = p.y + h + S(12);
    const float searchW = std::min(S(320), right * 0.36f);
    ImGui::SetCursorPos(ImVec2(p.x, y));
    // Esc no campo já o esvazia aqui; sem isto, a mesma tecla também sairia da lista.
    m_escUsed = m_search[0] != '\0' && ImGui::IsKeyPressed(ImGuiKey_Escape, false);
    if (searchInput("##busca", m_search, sizeof(m_search), tr("browser.search"), searchW, m_ctx.focusSearch)) { m_dirty = true; m_scrollTop = true; }
    ImGui::SetCursorPos(ImVec2(p.x + searchW + S(12), y));
    const char* types[] = {tr("type.all"), tr("type.tv"), tr("type.radio")};
    if (segmented("tipo", types, 3, &m_type)) { m_dirty = true; m_scrollTop = true; }

    std::string count = m_filtered.size() == m_total ? trf("count.channels", m_total)
                                                     : trf("count.filtered", m_filtered.size(), m_total);
    if (info.hidden) count += "  ·  " + trf("count.hidden", info.hidden);
    ImFont* f = fonts().small_;
    const float restoreW = info.hidden ? buttonWidth(tr("browser.restore")) : 0.0f;
    const float tw = f->CalcTextSizeA(f->FontSize, FLT_MAX, 0, count.c_str()).x;
    const ImVec2 origin = ImGui::GetWindowPos();
    const ImVec2 scroll(ImGui::GetScrollX(), ImGui::GetScrollY());
    drawTextFit(ImGui::GetWindowDrawList(), f,
                ImVec2(origin.x - scroll.x + p.x + right - restoreW - (info.hidden ? S(4) : 0) - tw,
                       origin.y - scroll.y + y + (h - f->FontSize) * 0.5f),
                tw + 1, col::kTextDim, count.c_str());
    if (info.hidden) {
        ImGui::SetCursorPos(ImVec2(p.x + right - restoreW, y));
        ImGui::BeginDisabled(checking);
        if (button(tr("browser.restore"), ButtonStyle::Quiet, restoreW, h, Icon::None, tr("browser.restore_tip"))) {
            m_ctx.state.playlists.restoreHidden(pl.id);
            m_ctx.state.check.message.clear();
            m_ctx.state.check.asking = false;
            m_ctx.state.bumpChannels();
            rebuild();
        }
        ImGui::EndDisabled();
    }
    ImGui::SetCursorPos(ImVec2(p.x, y + h + S(16)));
}

void ChannelBrowser::drawGroups() {
    searchInput("##buscacat", m_groupSearch, sizeof(m_groupSearch), tr("browser.search_category"), ImGui::GetContentRegionAvail().x);
    ImGui::BeginChild("##lista", ImGui::GetContentRegionAvail());
    const float w = ImGui::GetContentRegionAvail().x, h = S(32);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, S(2)));

    auto row = [&](const std::string& key, const std::string& name, std::size_t count) {
        const ImVec2 a = ImGui::GetCursorScreenPos(), b(a.x + w, a.y + h);
        ImGui::PushID(key.c_str());
        const bool on = m_group == key;
        if (ImGui::InvisibleButton("cat", ImVec2(w, h)) && !on) { m_group = key; m_dirty = true; m_scrollTop = true; }
        const bool hov = ImGui::IsItemHovered();
        const float t = animate(ImGui::GetItemID(), hov);
        if (ImGui::IsItemVisible()) {
            dl->AddRectFilled(a, b, on ? col::kSelected : mixColor(IM_COL32(38, 49, 70, 0), col::kCardHover, t), S(6));
            const std::string num = i18n::number(count);
            ImFont* sf = fonts().small_;
            const float nw = sf->CalcTextSizeA(sf->FontSize, FLT_MAX, 0, num.c_str()).x;
            dl->AddText(sf, sf->FontSize, ImVec2(std::floor(b.x - S(10) - nw), std::floor(a.y + (h - sf->FontSize) * 0.5f)), on ? col::kText : col::kTextDim, num.c_str());
            ImFont* f = fonts().regular;
            const bool cut = drawTextFit(dl, f, ImVec2(a.x + S(10), a.y + (h - f->FontSize) * 0.5f - S(1)), w - nw - S(28), col::kText, name.c_str());
            if (cut && hov) tooltip(name.c_str());
        }
        if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        ImGui::PopID();
    };
    const std::string needle = util::trim(m_groupSearch);
    if (needle.empty()) row("", tr("type.all"), m_total);
    bool any = needle.empty();
    for (const auto& g : m_groups) {
        const std::string name = g.key == kNoGroup ? tr("channel.no_category") : g.name;
        if (!needle.empty() && !util::icontains(name, needle)) continue;
        row(g.key, name, g.count);
        any = true;
    }
    if (!any) hint(tr("browser.no_category"));
    ImGui::PopStyleVar();
    ImGui::EndChild();
}

} // namespace dfiptv::ui
