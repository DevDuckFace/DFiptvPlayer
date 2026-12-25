#include "ui/MainView.h"
#include "ui/Args.h"
#include "ui/Fonts.h"
#include "ui/TextureCache.h"
#include "ui/Theme.h"
#include "ui/Thumbnails.h"
#include "app/App.h"
#include "core/Log.h"
#include "core/Util.h"

#include <imgui.h>
#include <nlohmann/json.hpp>

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>

namespace dfiptv::ui {

namespace {

constexpr int kConfigVersion = 2;

std::string settingsPath() {
    const std::string dir = argValue(L"--data-dir");
    return (dir.empty() ? util::appDataDir() : dir) + "\\config.json";
}

using VlcState = player::VlcPlayer::State;

// O que dizer numa célula sem vídeo.
std::string statusText(const player::MultiPlayer::Status& s) {
    if (s.offline) return tr("player.offline");
    if (s.queued) return tr("player.queued");
    if (s.state == VlcState::Playing) return s.type == models::ChannelType::Radio ? tr("player.playing") : tr("player.loading_video");
    if (!s.error.empty()) return i18n::text(s.error);   // caiu: diz por quê e quando tenta de novo
    if (s.reconnects > 0) return trf("player.reconnecting", s.reconnects);
    switch (s.state) {
        case VlcState::Idle:      return tr("player.queued");
        case VlcState::Opening:
        case VlcState::Buffering: return tr("player.connecting");
        case VlcState::Paused:    return tr("player.paused");
        case VlcState::Error:     return tr("player.offline");
        default:                  return tr("player.ended");
    }
}

// --test-perf: tempo do início do processo até o primeiro quadro, e o pior quadro a cada 5 s.
void logPerf() {
    static bool first = true;
    static double worst = 0.0, next = 0.0;
    static int count = 0;
    if (first) {
        first = false;
        perfMark("primeiro quadro");
        next = ImGui::GetTime() + 5.0;
        return;
    }
    worst = std::max(worst, ImGui::GetIO().DeltaTime * 1000.0);
    ++count;
    if (ImGui::GetTime() < next) return;
    LOG_I("perf: pior quadro " + std::to_string(static_cast<int>(worst)) + " ms, " + std::to_string(count / 5) + " quadros/s");
    worst = 0.0;
    count = 0;
    next = ImGui::GetTime() + 5.0;
}

bool failing(const player::MultiPlayer::Status& s) {
    if (s.queued) return false;
    return s.offline || (s.state != VlcState::Playing &&
                         (s.reconnects > 0 || s.state == VlcState::Error || s.state == VlcState::Ended || s.state == VlcState::Stopped));
}

} // namespace

MainView::MainView(App& app)
    : m_app(app),
      m_player(std::make_unique<player::MultiPlayer>(app.nativeWindowHandle())),
      m_ctx{app, m_state, *m_player} {
    perfMark("player criado");
    m_overlay = std::make_unique<CellOverlay>(app.nativeWindowHandle());
    m_overlay->setCallback([this](CellOverlay::Action a, const std::string& id, int v) { onOverlayAction(a, id, v); });
    ImGui::GetIO().MouseDoubleClickTime = static_cast<float>(GetDoubleClickTime()) / 1000.0f;
    g_debugAutoScroll = hasArg(L"--auto-scroll");

    m_state.favorites.load();
    loadSettings();
    // Listas grandes levam segundos para ler: a janela abre antes e já responde.
    m_app.runAsync([this, app = &m_app] {
        auto store = std::make_shared<storage::PlaylistStore>(argValue(L"--data-dir"));
        store->load();
        app->post([this, store] {
            m_state.playlists = std::move(*store);
            m_state.ready = true;
            m_state.bumpChannels();
            onPlaylistsLoaded();
            perfMark("playlists prontas");
        });
    });

    // Modos de teste (ver Args.h): abrem telas sem clique.
    const std::string section = argValue(L"--test-section");
    if (section == "player") m_section = Section::Player;
    else if (section == "favorites") m_section = Section::Favorites;
    else if (section == "config") m_section = Section::Config;
}

void MainView::onPlaylistsLoaded() {
    // Os canais já vêm do cache. Só baixa de novo o que passou de 12 h ou está vazio.
    std::vector<std::string> stale;
    for (const auto& pl : m_state.playlists.all())
        if (pl.channels.empty() || util::unixNow() - m_state.info(pl.id).updatedAt > 12 * 3600) stale.push_back(pl.id);
    for (const auto& id : stale) reloadPlaylist(m_ctx, id);
    if (!m_state.playlists.all().empty()) m_state.activePlaylistId = m_state.playlists.all().front().id;

    const std::string add = argValue(L"--add-playlist"), open = argValue(L"--open-playlist");
    std::string id;
    if (!open.empty())
        for (const auto& pl : m_state.playlists.all())
            if (pl.source == open || pl.name == open) id = pl.id;
    if (id.empty() && !(add.empty() && open.empty()))
        m_playlists.startAdd(add.empty() ? open : add, "", models::ChannelType::Tv, true);
    if (!id.empty()) m_openPlaylistId = m_state.activePlaylistId = id;
}

void MainView::goTo(Section section) {
    if (m_section == section) return;
    m_section = section;
    // No Player a rede é dos vídeos: solta as capturas que ninguém está vendo.
    if (section == Section::Player) Thumbnails::get().cancelAll();
    else m_overlay->hideNow();
}

void MainView::draw() {
    runTestModes();
    pollCheck(m_ctx);
    Thumbnails::get().setPlaybackLoad(m_player->activeStreams());
    handleShortcuts();

    const ImVec2 avail = ImGui::GetContentRegionAvail();
    if (!m_fsId.empty() && !m_player->isOpen(m_fsId)) setFullscreen("");

    // Tela cheia: só o vídeo.
    if (!m_fsId.empty()) {
        const auto status = m_player->status();
        ImGui::BeginChild("##cheia", avail);
        drawVideoArea(status);
        ImGui::EndChild();
        m_player->setVisible(true);
        m_player->tick();
        return;
    }

    const bool compact = avail.x < S(1080);
    const float menuW = compact ? S(60) : S(184);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(S(10), S(12)));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImGui::ColorConvertU32ToFloat4(col::kPanel));
    ImGui::BeginChild("##menu", ImVec2(menuW, avail.y), ImGuiChildFlags_AlwaysUseWindowPadding, ImGuiWindowFlags_NoScrollbar);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
    drawSidebar(menuW, compact);
    ImGui::EndChild();
    ImGui::SameLine(0, 0);

    const float pad = m_section == Section::Player ? S(12) : S(24);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(pad, m_section == Section::Player ? S(12) : S(16)));
    ImGui::BeginChild("##secao", ImVec2(avail.x - menuW, avail.y), ImGuiChildFlags_AlwaysUseWindowPadding,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar();
    m_ctx.goPlayer = false;
    switch (m_section) {
        case Section::Playlists: drawPlaylists(); break;
        case Section::Player:    drawPlayer();    break;
        case Section::Favorites: {
            bool go = false;
            m_favorites.draw(go);
            if (go) goTo(Section::Playlists);
            break;
        }
        case Section::Config:    drawConfig();    break;
    }
    // As janelas nativas do vídeo ficam por cima do ImGui: escondidas fora do
    // Player e enquanto houver diálogo ou menu aberto.
    m_modalOpen = ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
    ImGui::EndChild();
    if (m_languageChanged) { m_languageChanged = false; applyLanguage(); }
    if (m_ctx.goPlayer) goTo(Section::Player);
    if (m_section != Section::Player || m_player->count() == 0) m_overlay->hideNow();

    m_player->setVisible(m_section == Section::Player && !m_modalOpen);
    m_player->tick();
}

void MainView::handleShortcuts() {
    const ImGuiIO& io = ImGui::GetIO();
    const bool popup = ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
    // Esc não deve deixar o contorno de navegação em volta da tela inteira.
    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) ImGui::SetNavCursorVisible(false);
    m_ctx.focusSearch = !popup && io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_F, false);
    if (popup || io.WantTextInput || io.KeyCtrl || io.KeyAlt || m_section != Section::Player) return;
    const std::string id = m_player->selectedId();
    if (id.empty()) return;
    if (ImGui::IsKeyPressed(ImGuiKey_M, false)) toggleMute(id);
    if (ImGui::IsKeyPressed(ImGuiKey_F, false)) setFullscreen(m_fsId.empty() ? id : "");
}

// ---------------------------------------------------------------------------
// Menu lateral
// ---------------------------------------------------------------------------
void MainView::drawSidebar(float width, bool compact) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float inner = width - S(20);
    {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float sz = S(32);
        const float x = compact ? p.x + (inner - sz) * 0.5f : p.x + S(4);
        static const std::string logo = util::exeDir() + "\\assets\\duck.png";
        if (ImTextureID tex = TextureCache::get().textureFromFile(logo))
            dl->AddImage(tex, ImVec2(x, p.y), ImVec2(x + sz, p.y + sz));
        if (!compact) dl->AddText(fonts().medium, fonts().medium->FontSize, ImVec2(x + sz + S(10), std::floor(p.y + (sz - fonts().medium->FontSize) * 0.5f - S(1))), col::kText, "DF IPTV");
        ImGui::Dummy(ImVec2(inner, sz + S(12)));
    }

    const std::size_t playing = m_player->count();
    auto item = [&](const char* label, Icon icon, Section s) {
        const float h = S(42);
        const ImVec2 a = ImGui::GetCursorScreenPos(), b(a.x + inner, a.y + h);
        if (ImGui::InvisibleButton(label, ImVec2(inner, h))) {
            if (m_section == s && s == Section::Playlists) m_openPlaylistId.clear();
            goTo(s);
        }
        const bool hov = ImGui::IsItemHovered(), on = m_section == s;
        const float t = animate(ImGui::GetItemID(), hov);
        dl->AddRectFilled(a, b, on ? col::kSelected : mixColor(IM_COL32(38, 49, 70, 0), col::kCardHover, t), S(6));
        if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);

        const float cy = (a.y + b.y) * 0.5f;
        const ImU32 ink = on ? col::kText : mixColor(col::kTextDim, col::kText, t);
        const float ix = compact ? (a.x + b.x) * 0.5f : a.x + S(20);
        drawIcon(dl, icon, ImVec2(ix, cy), S(18), on ? col::kAccentHover : ink);
        ImFont* f = on ? fonts().medium : fonts().regular;
        if (!compact) dl->AddText(f, f->FontSize, ImVec2(a.x + S(42), std::floor(cy - f->FontSize * 0.5f - S(1))), ink, label);
        else if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) tooltip(label);

        if (s == Section::Player && playing > 0) {
            const std::string n = std::to_string(playing);
            if (compact) {
                ImFont* sf = fonts().small_;
                const float tw = sf->CalcTextSizeA(sf->FontSize, FLT_MAX, 0, n.c_str()).x;
                const ImVec2 c(b.x - S(8), a.y + S(9));
                dl->AddCircleFilled(c, S(9), col::kAccent, 24);
                dl->AddText(sf, sf->FontSize * 0.86f, ImVec2(c.x - tw * 0.43f, c.y - sf->FontSize * 0.45f), IM_COL32_WHITE, n.c_str());
            } else {
                drawPill(dl, ImVec2(b.x - S(8), cy - S(11)), n.c_str(), col::kAccent, IM_COL32_WHITE, true);
            }
        }
    };
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, S(4)));
    item(tr("nav.playlists"), Icon::List, Section::Playlists);
    item(tr("nav.player"), Icon::Watching, Section::Player);
    item(tr("nav.favorites"), Icon::Following, Section::Favorites);
    item(tr("nav.config"), Icon::Settings, Section::Config);
    ImGui::PopStyleVar();
}

void MainView::drawPlaylists() {
    if (!m_state.ready) {
        emptyState(Icon::List, tr("playlists.loading"), tr("playlists.loading_text"));
        return;
    }
    if (m_openPlaylistId.empty() || !m_state.playlists.find(m_openPlaylistId)) {
        m_openPlaylistId = m_playlists.draw();
        if (!m_openPlaylistId.empty()) m_state.activePlaylistId = m_openPlaylistId;
        return;
    }
    bool back = false;
    m_browser.draw(back);
    if (back) m_openPlaylistId.clear();
}

// ---------------------------------------------------------------------------
// Player
// ---------------------------------------------------------------------------
void MainView::drawPlayer() {
    if (m_player->count() == 0) {
        m_player->place(0, 0, 0, 0);
        if (emptyState(Icon::Watching, tr("player.empty"), tr("player.empty_text"), tr("common.see_playlists")))
            goTo(Section::Playlists);
        return;
    }
    const std::vector<Status> status = m_player->status();

    // Barra enxuta: modo, quantidade e fechar todos.
    const float right = ImGui::GetContentRegionAvail().x, h = S(32);
    const ImVec2 p = ImGui::GetCursorPos();
    const char* modes[] = {tr("player.grid"), tr("player.tabs")};
    int mode = m_player->layout() == Layout::Tabs ? 1 : 0;
    if (segmented("modo", modes, 2, &mode, h)) m_player->setLayout(mode ? Layout::Tabs : Layout::Grid);
    ImGui::SameLine(0, S(12));
    ImGui::SetCursorPosY(p.y + (h - fonts().small_->FontSize) * 0.5f);
    hint(trf("count.open", status.size()).c_str());
    const float closeW = buttonWidth(tr("player.close_all"));
    ImGui::SetCursorPos(ImVec2(p.x + right - closeW, p.y));
    const bool closeAll = button(tr("player.close_all"), ButtonStyle::Secondary, closeW, h);
    ImGui::SetCursorPos(ImVec2(p.x, p.y + h + S(8)));

    drawPlayerTabs(status);
    if (!m_player->lastError().empty()) {
        textWrapped(i18n::text(m_player->lastError()).c_str(), col::kError);
    }
    drawVideoArea(status);
    if (closeAll) m_player->closeAll();
}

// Uma aba por canal, em uma linha só; a roda do mouse rola quando não cabem.
void MainView::drawPlayerTabs(const std::vector<Status>& status) {
    const float h = S(34), gap = S(4);
    const float avail = ImGui::GetContentRegionAvail().x;
    const float w = std::clamp(std::floor((avail - gap * (status.size() - 1)) / status.size()), S(128), S(200));
    std::string toClose, toSelect;

    ImGui::BeginChild("##abas", ImVec2(avail, h), 0, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    if (ImGui::IsWindowHovered() && ImGui::GetIO().MouseWheel != 0.0f)
        ImGui::SetScrollX(ImGui::GetScrollX() - ImGui::GetIO().MouseWheel * w);
    const ImVec2 o = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    for (std::size_t i = 0; i < status.size(); ++i) {
        const Status& s = status[i];
        const ImVec2 a(std::floor(o.x + i * (w + gap)), o.y), b(a.x + w, a.y + h);
        ImGui::PushID(s.id.c_str());
        ImGui::SetCursorScreenPos(a);
        ImGui::SetNextItemAllowOverlap();
        if (ImGui::InvisibleButton("aba", ImVec2(w, h))) toSelect = s.id;
        const bool hov = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenOverlappedByItem);
        if (hov && ImGui::IsMouseReleased(ImGuiMouseButton_Middle)) toClose = s.id;
        const float t = animate(ImGui::GetItemID(), hov);
        dl->AddRectFilled(a, b, s.selected ? col::kSelected : mixColor(col::kPanel, col::kCardHover, t), S(6));
        if (s.selected) {
            dl->AddRectFilled(ImVec2(a.x + S(8), b.y - S(2)), ImVec2(b.x - S(8), b.y), col::kAccentHover, S(1));
            if (m_tabsShown != s.id) { ImGui::SetScrollHereX(0.5f); m_tabsShown = s.id; }
        }
        const float cy = (a.y + b.y) * 0.5f;
        const ImU32 dot = failing(s) ? col::kLive : s.state == VlcState::Playing ? col::kOk : col::kWarn;
        dl->AddCircleFilled(ImVec2(a.x + S(14), cy), S(3.5f), dot, 16);
        const bool showX = hov || s.selected;
        ImFont* f = fonts().small_;
        const ChannelLabel label = splitChannelName(s.name);
        drawTextFit(dl, f, ImVec2(a.x + S(26), cy - f->FontSize * 0.5f), w - S(26) - (showX ? S(30) : S(10)),
                    s.selected || hov ? col::kText : col::kTextDim, label.name.c_str());
        // A dica abre para cima: embaixo fica a janela do vídeo, que a cobriria.
        auto tipAbove = [&](const char* text) {
            if (!ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) return;
            const bool left = a.x < ImGui::GetWindowPos().x + avail * 0.5f;
            ImGui::SetNextWindowPos(ImVec2(left ? a.x : b.x, a.y - S(4)), ImGuiCond_Always, ImVec2(left ? 0.0f : 1.0f, 1.0f));
            tooltip(text);
        };
        tipAbove(s.name.c_str());
        if (showX) {
            ImGui::SetCursorScreenPos(ImVec2(b.x - S(27), a.y + S(5)));
            ImGui::SetNextItemAllowOverlap();
            if (iconButton("x", Icon::Close, S(24), S(24))) { toClose = s.id; toSelect.clear(); }
            tipAbove(tr("channel.close"));
        }
        ImGui::PopID();
    }
    ImGui::SetCursorScreenPos(o);
    ImGui::Dummy(ImVec2(status.size() * (w + gap) - gap, h));
    // Sombra na borda quando há abas fora da vista.
    const ImVec2 wp = ImGui::GetWindowPos();
    const float fade = S(48);
    const ImU32 solid = col::kBg, clear = solid & ~IM_COL32_A_MASK;
    if (ImGui::GetScrollX() > 1)
        dl->AddRectFilledMultiColor(wp, ImVec2(wp.x + fade, wp.y + h), solid, clear, clear, solid);
    if (ImGui::GetScrollX() < ImGui::GetScrollMaxX() - 1)
        dl->AddRectFilledMultiColor(ImVec2(wp.x + avail - fade, wp.y), ImVec2(wp.x + avail, wp.y + h), clear, solid, solid, clear);
    // Seta sobre a sombra: mostra que há mais abas e anda duas por clique.
    auto arrow = [&](const char* id, Icon icon, float x, float move) {
        const ImVec2 a(x, wp.y), b(x + S(26), wp.y + h);
        ImGui::SetCursorScreenPos(a);
        if (ImGui::InvisibleButton(id, ImVec2(b.x - a.x, h))) ImGui::SetScrollX(ImGui::GetScrollX() + move);
        const bool hov = ImGui::IsItemHovered();
        dl->AddRectFilled(a, b, hov ? col::kCardHover : col::kCard, S(6));
        drawIcon(dl, icon, ImVec2((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f), S(14), col::kText);
        if (hov) { ImGui::SetMouseCursor(ImGuiMouseCursor_Hand); toSelect.clear(); toClose.clear(); }
    };
    if (ImGui::GetScrollX() > 1) arrow("antes", Icon::ChevronLeft, wp.x, -2 * (w + gap));
    if (ImGui::GetScrollX() < ImGui::GetScrollMaxX() - 1) arrow("depois", Icon::ChevronRight, wp.x + avail - S(26), 2 * (w + gap));
    ImGui::EndChild();

    if (!toSelect.empty()) m_player->select(toSelect);
    if (!toClose.empty()) m_player->close(toClose);
}

void MainView::drawVideoArea(const std::vector<Status>& status) {
    const ImVec2 p = ImGui::GetCursorScreenPos(), sz = ImGui::GetContentRegionAvail();
    const ImVec2 vp = ImGui::GetMainViewport()->Pos;
    const bool full = !m_fsId.empty();
    // Uma folga em volta deixa ver a borda azul: a janela nativa cobre o que está embaixo dela.
    const float inset = full ? 0.0f : S(2);
    if (sz.x > 1.0f && sz.y > 1.0f)
        m_player->place(static_cast<int>(p.x - vp.x + inset), static_cast<int>(p.y - vp.y + inset),
                        static_cast<int>(sz.x - inset * 2), static_cast<int>(sz.y - inset * 2));

    ImDrawList* dl = ImGui::GetWindowDrawList();
    bool onButton = false;
    for (const auto& s : status) {
        if (s.width <= 0 || s.height <= 0) continue;
        if (m_player->layout() == Layout::Tabs && !s.selected) continue;
        const ImVec2 a(vp.x + s.x, vp.y + s.y), b(a.x + s.width, a.y + s.height);
        if (!s.hasVideo) {
            // Sem vídeo (rádio, conectando, fora do ar): logo, nome, estado e, se falhou, nova tentativa.
            dl->PushClipRect(a, b, true);
            dl->AddRectFilled(a, b, col::kPanel);
            const bool failed = failing(s), small = s.height < S(190);
            const ChannelLabel label = splitChannelName(s.name);
            // Célula baixa com falha: sem logo, para caber o botão acima da barra de controles.
            const float logoH = small ? (failed ? 0.0f : S(40)) : std::min(S(96), s.height * 0.28f);
            const float btn = failed ? S(30) + S(10) : 0.0f;
            const float logoGap = logoH > 0.0f ? S(12) : 0.0f;
            const float total = logoH + logoGap + S(22) + S(22) + btn;
            const float cx = (a.x + b.x) * 0.5f;
            // Reserva embaixo o espaço da barra de controles.
            float y = a.y + std::max(S(6), (s.height - S(30) - total) * 0.5f);
            int lw = 0, lh = 0;
            const ImTextureID logo = s.logo.empty() || logoH <= 0.0f ? ImTextureID{} : TextureCache::get().texture(s.logo, &lw, &lh);
            if (logo && lw > 0 && lh > 0) {
                const float k = std::min(logoH / lh, std::min(S(200), s.width * 0.6f) / lw);
                const ImVec2 half(lw * k * 0.5f, lh * k * 0.5f), c(cx, y + logoH * 0.5f);
                dl->AddRectFilled(ImVec2(c.x - half.x - S(10), y - S(6)), ImVec2(c.x + half.x + S(10), y + logoH + S(6)), col::kThumb, S(6));
                dl->AddImage(logo, ImVec2(c.x - half.x, c.y - half.y), ImVec2(c.x + half.x, c.y + half.y));
            } else if (logoH > 0.0f) {
                drawIcon(dl, s.type == models::ChannelType::Radio ? Icon::Radio : Icon::Watching, ImVec2(cx, y + logoH * 0.5f), logoH * 0.7f, col::kTextDim);
            }
            y += logoH + logoGap;
            auto centered = [&](ImFont* f, const char* text, ImU32 color) {
                const float maxW = s.width - S(24), w = std::min(maxW, textWidth(f, text));
                drawTextFit(dl, f, ImVec2(cx - w * 0.5f, y), maxW, color, text);
                y += S(22);
            };
            centered(fonts().medium, label.name.c_str(), col::kText);
            centered(fonts().small_, statusText(s).c_str(), failed ? col::kError : col::kTextDim);
            if (failed) {
                ImGui::PushID(s.id.c_str());
                const float w = buttonWidth(tr("common.retry"));
                ImGui::SetCursorScreenPos(ImVec2(std::floor(cx - w * 0.5f), std::floor(y + S(10))));
                if (button(tr("common.retry"), ButtonStyle::Secondary, w, S(30))) m_player->reload(s.id);
                onButton |= ImGui::IsItemHovered();
                ImGui::PopID();
            }
            dl->PopClipRect();
        }
        if (s.selected && !full) dl->AddRect(ImVec2(a.x - S(1), a.y - S(1)), ImVec2(b.x + S(1), b.y + S(1)), col::kAccentHover, 0, 0, S(2));
    }

    // Clique e roda sobre o vídeo: a janela nativa fica desabilitada, então o mouse
    // chega à principal. Coordenadas do cliente, as mesmas de place().
    const bool over = ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(p, ImVec2(p.x + sz.x, p.y + sz.y));
    if (over && !onButton && !m_modalOpen) {
        const ImVec2 m = ImGui::GetMousePos();
        const POINT cursor{static_cast<LONG>(m.x - vp.x), static_cast<LONG>(m.y - vp.y)};
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            const std::string hit = m_player->handleClick(cursor.x, cursor.y);
            if (hasArg(L"--test-log-clicks")) LOG_I("click " + std::to_string(cursor.x) + "," + std::to_string(cursor.y) + " hit=" + hit);
            // Duplo clique: abre a célula sozinha; de novo, volta à grade.
            if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && !hit.empty()) {
                if (full) setFullscreen("");
                else m_player->setLayout(m_player->layout() == Layout::Grid ? Layout::Tabs : Layout::Grid);
            }
        }
        if (const float wheel = ImGui::GetIO().MouseWheel; wheel != 0.0f)
            if (const std::string id = m_player->cellAt(cursor.x, cursor.y); !id.empty())
                m_player->setVolume(id, std::clamp(m_player->volume(id) + static_cast<int>(std::lround(wheel * 5.0f)), 0, 100));
    }
    if (!m_modalOpen && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        if (full) setFullscreen("");
        else if (m_player->layout() == Layout::Tabs) m_player->setLayout(Layout::Grid);
    }
    updateOverlay(status, vp);
}

// Barra sobre a célula com o mouse (ou enquanto ele estiver nela); some esmaecendo
// 1,5 s depois que o mouse sai ou para.
void MainView::updateOverlay(const std::vector<Status>& status, ImVec2 vp) {
    const unsigned long long now = GetTickCount64();
    const ImVec2 mouse = ImGui::GetMousePos();
    static ImVec2 s_lastMouse;
    static const bool forced = hasArg(L"--test-overlay");
    const bool moved = std::fabs(mouse.x - s_lastMouse.x) + std::fabs(mouse.y - s_lastMouse.y) > 1.0f;
    s_lastMouse = mouse;
    const bool tabs = m_player->layout() == Layout::Tabs;
    const Status* cur = nullptr;
    for (const auto& s : status) {
        if (s.width <= 0 || (tabs && !s.selected)) continue;
        if (forced && m_overlayId.empty()) m_overlayId = s.id;
        if (moved && mouse.x >= vp.x + s.x && mouse.x < vp.x + s.x + s.width && mouse.y >= vp.y + s.y && mouse.y < vp.y + s.y + s.height) {
            m_overlayId = s.id;
            m_lastHover = now;
        }
        if (s.id == m_overlayId) cur = &s;
    }
    if (m_modalOpen || IsIconic(static_cast<HWND>(m_app.nativeWindowHandle()))) { m_overlay->hideNow(); return; }
    if (!cur || (!forced && now - m_lastHover >= 1500 && m_overlay->idleMs() >= 1500)) { m_overlay->hide(); return; }

    CellOverlay::State st;
    st.id = cur->id;
    st.name = splitChannelName(cur->name).name;
    st.volume = cur->volume;
    st.selected = cur->selected;
    st.muted = m_player->muted(cur->id);
    st.fullscreen = m_fsId == cur->id;
    m_overlay->show(st, cur->x, cur->y, cur->width, cur->height, uiScale());
}

void MainView::toggleMute(const std::string& id) {
    if (m_player->selectedId() != id) {
        m_player->select(id);
        m_player->setMuted(id, false);
    } else {
        m_player->setMuted(id, !m_player->muted(id));
    }
}

void MainView::onOverlayAction(CellOverlay::Action action, const std::string& id, int value) {
    if (!m_player->isOpen(id)) return;
    switch (action) {
        case CellOverlay::Action::Audio:      toggleMute(id); break;
        case CellOverlay::Action::Volume:     m_player->setVolume(id, value); break;
        case CellOverlay::Action::Reload:     m_player->reload(id); break;
        case CellOverlay::Action::Fullscreen: setFullscreen(m_fsId == id ? "" : id); break;
        case CellOverlay::Action::Close:      m_player->close(id); break;
    }
}

// Janela sem bordas no monitor atual, só com esse canal; "" volta ao que era.
void MainView::setFullscreen(const std::string& id) {
    if (id.empty()) {
        if (m_fsId.empty()) return;
        m_fsId.clear();
        m_player->setLayout(m_fsPrevLayout);
        m_app.setWindowFullscreen(false);
        return;
    }
    if (!m_player->isOpen(id)) return;
    if (m_fsId.empty()) m_fsPrevLayout = m_player->layout();
    m_fsId = id;
    m_player->select(id);
    m_player->setLayout(Layout::Tabs);
    goTo(Section::Player);
    m_app.setWindowFullscreen(true);
}

// ---------------------------------------------------------------------------
// Config
// ---------------------------------------------------------------------------
void MainView::drawConfig() {
    title(tr("nav.config"));
    ImGui::Dummy(ImVec2(0, S(8)));
    ImGui::BeginChild("##config", ImGui::GetContentRegionAvail());
    bool changed = false;
    const float w = std::min(ImGui::GetContentRegionAvail().x, S(720));

    auto group = [&](const char* name, auto&& body) {
        beginPanel(name, ImVec2(w, 0), S(16), true);
        subtitle(name);
        ImGui::Dummy(ImVec2(0, 0));
        body();
        endPanel();
        ImGui::Dummy(ImVec2(0, S(4)));
    };

    group(tr("config.language"), [&] {
        hint(tr("config.language_hint"));
        const char* names[static_cast<int>(i18n::Lang::Count)];
        for (int i = 0; i < static_cast<int>(i18n::Lang::Count); ++i) names[i] = i18n::nativeName(static_cast<i18n::Lang>(i));
        int lang = static_cast<int>(i18n::language());
        if (dropdown("idioma", names, static_cast<int>(i18n::Lang::Count), &lang, S(280))) {
            m_settings.language = i18n::code(static_cast<i18n::Lang>(lang));
            m_languageChanged = changed = true;
        }
    });

    group(tr("nav.player"), [&] {
        ImGui::TextUnformatted(tr("config.startup_mode"));
        hint(tr("config.startup_mode_hint"));
        const char* modes[] = {tr("player.grid"), tr("player.tabs")};
        if (segmented("modo", modes, 2, &m_settings.layout)) {
            m_player->setLayout(m_settings.layout == 1 ? Layout::Tabs : Layout::Grid);
            changed = true;
        }
        ImGui::Dummy(ImVec2(0, 0));
        ImGui::TextUnformatted(tr("config.grid_quality"));
        hint(tr("config.grid_quality_hint"));
        const char* levels[] = {tr("config.quality_low"), tr("config.quality_medium"), tr("config.quality_high")};
        bool playback = segmented("qualidade", levels, 3, &m_settings.gridQuality);
        ImGui::Dummy(ImVec2(0, 0));
        ImGui::TextUnformatted(tr("config.decoder"));
        hint(tr("config.decoder_hint"));
        const char* decoders[] = {tr("config.decoder_gpu"), tr("config.decoder_cpu")};
        playback |= segmented("decodificador", decoders, 2, &m_settings.decoder);
        if (playback) {
            applyPlayback();
            changed = true;
        }
    });

    group(tr("config.thumbs"), [&] {
        ImGui::TextUnformatted(tr("config.thumbs_count"));
        hint(tr("config.thumbs_hint"));
        const char* choice[] = {tr("config.auto"), tr("config.manual")};
        int manual = m_settings.maxThumbs > 0 ? 1 : 0;
        if (segmented("auto", choice, 2, &manual)) {
            m_settings.maxThumbs = manual ? std::max(1, Thumbnails::get().concurrency()) : 0;
            changed = true;
        }
        if (m_settings.maxThumbs > 0) {
            ImGui::SetNextItemWidth(S(280));
            changed |= ImGui::SliderInt("##cap", &m_settings.maxThumbs, 1, 32, "%d", ImGuiSliderFlags_AlwaysClamp);
            fieldBorder();
        }
        if (changed) Thumbnails::get().setMaxConcurrent(m_settings.maxThumbs);
        ImGui::Dummy(ImVec2(0, 0));
        if (button(tr("config.clear_thumbs"))) Thumbnails::get().clearCache();
    });

    group(tr("config.network"), [&] {
        ImGui::TextUnformatted(tr("config.user_agent"));
        hint(tr("config.user_agent_hint"));
        char ua[256];
        std::snprintf(ua, sizeof(ua), "%s", m_settings.userAgent.c_str());
        if (inputText("##ua", ua, sizeof(ua), tr("config.user_agent_empty"))) {
            m_settings.userAgent = m_state.defaultUserAgent = util::trim(ua);
            changed = true;
        }
    });

    group(tr("config.about"), [&] {
        ImGui::TextUnformatted("DF IPTV Player " DFIPTV_VERSION);
        hint(trf("config.playback_by", player::VlcPlayer::versionString()).c_str());
        hint(tr("config.shortcuts"));
    });
    ImGui::EndChild();
    if (changed) saveSettings();
}

void MainView::applyLanguage() {
    i18n::Lang lang = i18n::systemLanguage();
    i18n::fromCode(m_settings.language, lang);
    if (lang == i18n::language()) return;
    i18n::setLanguage(lang);
    requestFontReload();   // o chinês precisa de letras que os outros não usam
}

// Qualidade na grade e placa de vídeo ou processador.
void MainView::applyPlayback() {
    using player::MultiPlayer;
    m_player->setGridQuality(m_settings.gridQuality == 2   ? MultiPlayer::GridQuality::High
                             : m_settings.gridQuality == 1 ? MultiPlayer::GridQuality::Medium : MultiPlayer::GridQuality::Low);
    m_player->setDecoder(m_settings.decoder == 1 ? MultiPlayer::Decoder::Cpu : MultiPlayer::Decoder::Gpu);
}

void MainView::applySavedLanguage() {
    std::ifstream in(util::widen(settingsPath()));
    const nlohmann::json j = nlohmann::json::parse(in, nullptr, false);
    i18n::Lang lang = i18n::systemLanguage();
    if (j.is_object())
        if (const auto it = j.find("language"); it != j.end() && it->is_string()) i18n::fromCode(it->get<std::string>(), lang);
    i18n::setLanguage(lang);
}

void MainView::loadSettings() {
    bool migrated = false;
    if (std::ifstream in(util::widen(settingsPath())); in) {
        try {
            const nlohmann::json j = nlohmann::json::parse(in);
            // Um valor de tipo errado vira o padrão só dele, sem derrubar os outros.
            auto number = [&](const char* key, int fallback) {
                const auto it = j.find(key);
                return it != j.end() && it->is_number_integer() ? it->get<int>() : fallback;
            };
            auto word = [&](const char* key) {
                const auto it = j.find(key);
                return it != j.end() && it->is_string() ? it->get<std::string>() : std::string();
            };
            m_settings.layout = number("layout", 0);
            // Ausentes em quem vem da 1.4.0: valem os padrões.
            const std::string quality = word("gridQuality");
            m_settings.gridQuality = quality == "high" ? 2 : quality == "medium" ? 1 : 0;
            m_settings.decoder = word("decoder") == "cpu" ? 1 : 0;
            m_settings.maxThumbs = std::clamp(number("maxThumbs", 0), 0, 32);
            m_settings.userAgent = word("userAgent");
            m_settings.language = word("language");
            // Versão 2: o limite antigo (padrão baixo) deixava as miniaturas lentas.
            if (number("configVersion", 1) < 2) {
                m_settings.maxThumbs = 0;
                migrated = true;
            }
        } catch (const std::exception& e) {
            LOG_W(std::string("config.json inválido, usando os padrões: ") + e.what());
        }
    }
    applyLanguage();
    m_state.defaultUserAgent = m_settings.userAgent;
    m_player->setLayout(m_settings.layout == 1 ? Layout::Tabs : Layout::Grid);
    applyPlayback();
    Thumbnails::get().setMaxConcurrent(m_settings.maxThumbs);
    if (migrated) saveSettings();
}

void MainView::saveSettings() const {
    const nlohmann::json j{{"configVersion", kConfigVersion},
                           {"layout", m_settings.layout},
                           {"gridQuality", m_settings.gridQuality == 2 ? "high" : m_settings.gridQuality == 1 ? "medium" : "low"},
                           {"decoder", m_settings.decoder == 1 ? "cpu" : "gpu"},
                           {"maxThumbs", m_settings.maxThumbs},
                           {"userAgent", m_settings.userAgent},
                           {"language", m_settings.language}};
    if (std::ofstream out(util::widen(settingsPath())); out) out << j.dump(2);
}

// ---------------------------------------------------------------------------
// Modos de teste (ver Args.h): ações que dependem dos canais já carregados
// ---------------------------------------------------------------------------
void MainView::runTestModes() {
    static const int openN = std::atoi(argValue(L"--test-open-n").c_str());
    static const int selectN = std::atoi(argValue(L"--test-select").c_str());
    static const bool check = hasArg(L"--test-check"), silent = hasArg(L"--test-window");
    static bool opened = false, checked = false, selected = false;
    if (static const bool perf = hasArg(L"--test-perf"); perf) logPerf();
    static int frames = 0;

    // --test-input "s:x,y;s:x,y,2;s:key=ctrl+f;s:text=abc;s:wheel=x,y,n": entrada simulada dentro do app.
    struct Step { double at; std::string kind, arg; float x, y; int count, step; };
    static std::vector<Step> steps = [] {
        std::vector<Step> v;
        for (const auto& part : util::split(argValue(L"--test-input"), ';')) {
            const auto colon = part.find(':');
            if (colon == std::string::npos) continue;
            Step c{std::atof(part.c_str()), "", part.substr(colon + 1), 0, 0, 1, 0};
            if (const auto eq = c.arg.find('='); eq != std::string::npos) { c.kind = c.arg.substr(0, eq); c.arg = c.arg.substr(eq + 1); }
            if (c.kind.empty() || c.kind == "wheel") {
                const auto xy = util::split(c.arg, ',');
                if (xy.size() < 2) continue;
                c.x = static_cast<float>(std::atof(xy[0].c_str()));
                c.y = static_cast<float>(std::atof(xy[1].c_str()));
                if (xy.size() > 2) c.count = std::atoi(xy[2].c_str());
            }
            v.push_back(c);
        }
        return v;
    }();
    ImGuiIO& io = ImGui::GetIO();
    for (auto& c : steps) {
        const int last = c.kind.empty() ? c.count * 2 : 1;
        if (c.step > last || ImGui::GetTime() < c.at + c.step * 0.08) continue;
        if (c.kind == "key") {
            const bool ctrl = c.arg.rfind("ctrl+", 0) == 0, down = c.step == 0;
            const std::string k = ctrl ? c.arg.substr(5) : c.arg;
            if (ctrl) io.AddKeyEvent(ImGuiMod_Ctrl, down);
            io.AddKeyEvent(k == "esc" ? ImGuiKey_Escape : k == "enter" ? ImGuiKey_Enter
                                      : static_cast<ImGuiKey>(ImGuiKey_A + (k.empty() ? 0 : k[0] - 'a')), down);
        } else if (c.kind == "text") {
            if (c.step == 0) io.AddInputCharactersUTF8(c.arg.c_str());
        } else if (c.step == 0) {
            io.AddMousePosEvent(c.x, c.y);
        } else if (c.kind == "wheel") {
            io.AddMouseWheelEvent(0.0f, static_cast<float>(c.count));
        } else {
            io.AddMouseButtonEvent(0, c.step % 2 == 1);
        }
        ++c.step;
    }
    static bool dialog = argValue(L"--test-dialog") == "add";
    if (dialog && ImGui::GetTime() > 1.0) { dialog = false; m_playlists.requestAdd(); }
    static bool fullscreen = hasArg(L"--test-fullscreen");
    if (fullscreen && m_player->count() > 0 && ImGui::GetTime() > 5.0) { fullscreen = false; setFullscreen(m_player->openIds().front()); }
    const models::Playlist* pl = m_state.activePlaylist();
    if (!pl || pl->channels.empty() || m_state.loading.count(pl->id)) return;
    ++frames;
    if (openN > 0 && !opened) {
        opened = true;
        for (std::size_t i = 0; i < pl->channels.size() && i < static_cast<std::size_t>(openN); ++i) {
            const std::string id = pl->channels[i].id;
            openChannel(m_ctx, pl->channels[i]);
            if (silent) m_player->setMuted(id, true);
        }
    }
    if (selectN > 0 && !selected && frames > 5) { selected = true; m_browser.selectFirst(selectN); }
    if (check && !checked) { checked = true; startCheck(m_ctx, pl->id); }
}

} // namespace dfiptv::ui
