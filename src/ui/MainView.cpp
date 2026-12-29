#include "ui/MainView.h"
#include "player/AudioTap.h"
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
constexpr float kBarHeight = 48.0f;

std::string settingsPath() {
    const std::string dir = argValue(L"--data-dir");
    return (dir.empty() ? util::appDataDir() : dir) + "\\config.json";
}

// --test-input "s:real=x,y": posição que o Windows informaria, sem nenhuma mensagem de mouse.
bool g_fakeCursorOn = false;
POINT g_fakeCursor{};

// Onde o cursor está de verdade, sem depender das mensagens do mouse. Só vale com a janela em
// primeiro plano e o cursor no monitor dela.
bool realCursor(HWND window, POINT& p) {
    if (g_fakeCursorOn) { p = g_fakeCursor; return true; }
    return GetForegroundWindow() == window && GetCursorPos(&p) &&
           MonitorFromPoint(p, MONITOR_DEFAULTTONULL) == MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST);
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

namespace {
// O áudio vem da captura do player; quem lê é uma thread do serviço.
std::unique_ptr<subtitles::SubtitleService> createSubtitles() {
    subtitles::AudioInput in;
    in.read = [](std::vector<subtitles::AudioBlock>& out, std::chrono::milliseconds wait) {
        static std::vector<player::AudioBlock> blocks;   // read() roda numa thread só
        blocks.clear();
        if (!player::AudioTap::instance().read(blocks, wait)) return false;
        for (auto& b : blocks) out.push_back({std::move(b.mono), b.rate, b.pts, b.source, b.restart});
        return true;
    };
    in.now = &player::AudioTap::now;
    in.source = [] { return player::AudioTap::instance().source(); };
    in.available = [] { return player::AudioTap::instance().available(); };
    subtitles::Paths paths = subtitles::installedPaths();
    if (const std::string dir = argValue(L"--data-dir"); !dir.empty()) paths.dataDir = dir;   // teste: não mexe nas escolhas da pessoa
    return subtitles::createSubtitleService(paths, in);
}
} // namespace

MainView::MainView(App& app)
    : m_app(app),
      m_player(std::make_unique<player::MultiPlayer>(app.nativeWindowHandle())),
      m_ctx{app, m_state, *m_player},
      m_subtitles(createSubtitles()) {
    perfMark("player criado");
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

MainView::~MainView() {
    if (m_saveAt > 0.0) saveSettings();   // fechou logo depois de mexer no volume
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
}

void MainView::draw() {
    runTestModes();
    pollCheck(m_ctx);
    Thumbnails::get().setPlaybackLoad(m_player->activeStreams());
    handleShortcuts();
    if (m_saveAt > 0.0 && ImGui::GetTime() >= m_saveAt) { m_saveAt = 0.0; saveSettings(); }

    const ImVec2 avail = ImGui::GetContentRegionAvail();
    if (!m_fsId.empty() && !m_player->isOpen(m_fsId)) setFullscreen("");

    // Tela cheia: só o vídeo e, com o mouse em movimento, a barra.
    if (!m_fsId.empty()) {
        drawFullscreen(m_player->status());
        drawSubtitleDialog();
        m_modalOpen = ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
        m_player->setVisible(!m_modalOpen);
        m_player->tick();
        m_subtitleView.finish(m_app.nativeWindowHandle(), !m_modalOpen);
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
    if (m_section != Section::Player || m_player->count() == 0) syncSubtitles(m_player->status());   // o som continua: a legenda também
    drawSubtitleDialog();
    if (m_languageChanged) { m_languageChanged = false; applyLanguage(); }
    if (m_ctx.goPlayer) goTo(Section::Player);

    m_player->setVisible(m_section == Section::Player && !m_modalOpen);
    m_player->tick();
    m_subtitleView.finish(m_app.nativeWindowHandle(), !m_modalOpen);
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
    if (ImGui::IsKeyPressed(ImGuiKey_M, false)) m_player->setMuted(!m_player->muted());
    if (ImGui::IsKeyPressed(ImGuiKey_F, false)) setFullscreen(m_fsId.empty() ? id : "");
    if (m_fsId.empty()) return;
    const int step = (ImGui::IsKeyPressed(ImGuiKey_UpArrow) ? 5 : 0) - (ImGui::IsKeyPressed(ImGuiKey_DownArrow) ? 5 : 0);
    if (step == 0) return;
    setVolume(m_player->volume() + step);
    m_fsBarUntil = ImGui::GetTime() + 2.5;
    ImGui::SetNavCursorVisible(false);   // a seta também anda pelos botões do ImGui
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
    const float closeW = buttonWidth(tr("player.close_all"));
    if (const char* notice = decoderNotice(); *notice) {   // no lugar da contagem, em até duas linhas
        const ImVec2 from = ImGui::GetCursorPos();
        const float  room = p.x + right - closeW - S(16) - from.x;
        ImGui::PushFont(fonts().small_);
        const float textH = ImGui::CalcTextSize(notice, nullptr, false, room).y;
        ImGui::PopFont();
        ImGui::SetCursorPos(ImVec2(from.x, p.y + std::floor((h - textH) * 0.5f)));
        ImGui::PushFont(fonts().small_);
        textWrapped(notice, col::kText, room);
        ImGui::PopFont();
    } else {
        hint(trf("count.open", status.size()).c_str());
    }
    ImGui::SetCursorPos(ImVec2(p.x + right - closeW, p.y));
    const bool closeAll = button(tr("player.close_all"), ButtonStyle::Secondary, closeW, h);
    ImGui::SetCursorPos(ImVec2(p.x, p.y + h + S(8)));

    drawPlayerTabs(status);
    if (!m_player->lastError().empty()) {
        textWrapped(i18n::text(m_player->lastError()).c_str(), col::kError);
    }
    // A barra tem o seu espaço: nenhum vídeo passa por cima dela.
    const ImVec2 area = ImGui::GetContentRegionAvail(), at = ImGui::GetCursorPos();
    const bool grid = m_player->layout() == Layout::Grid, subs = subtitlesOn();
    // Na Grade a legenda também: uma faixa de altura fixa, para os vídeos não mudarem de tamanho.
    const float stripH = grid && subs ? m_subtitleView.stripHeight(area.y) : 0.0f;
    const float barH = S(kBarHeight), below = barH + S(8) + (stripH > 0.0f ? stripH + S(8) : 0.0f);
    const float videoH = std::max(1.0f, area.y - below);
    const ImVec2 screen = ImGui::GetCursorScreenPos();
    drawVideoArea(status, ImVec2(area.x, videoH));
    syncSubtitles(status);
    if (stripH > 0.0f) {
        ImGui::SetCursorPos(ImVec2(at.x, at.y + videoH + S(8)));
        m_subtitleView.drawStrip(ImVec2(area.x, stripH));
    }
    if (!grid && subs) {
        const ImVec2 end(screen.x + area.x, screen.y + videoH);
        m_subtitleView.drawOverlay(screen, end, end.y - std::max(S(12), videoH * 0.04f));
    }
    cutVideo("", 0);
    ImGui::SetCursorPos(ImVec2(at.x, at.y + area.y - barH));
    drawControlBar(status, ImVec2(area.x, barH));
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

void MainView::drawVideoArea(const std::vector<Status>& status, ImVec2 sz) {
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const ImVec2 vp = ImGui::GetMainViewport()->Pos;
    const bool full = !m_fsId.empty();
    // O contorno do selecionado fica no espaço entre as células: a janela nativa cobre o que está embaixo dela.
    const float ring = S(3);
    const int gap = (static_cast<int>(ring) + 2) / 2 * 2;   // par: metade de cada lado da célula
    const float inset = full || m_player->layout() == Layout::Tabs ? 0.0f : ring - static_cast<float>(gap / 2);
    m_player->setCellGap(gap);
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
            // Célula baixa com falha: sem logo, para caber o botão.
            const float logoH = small ? (failed ? 0.0f : S(40)) : std::min(S(96), s.height * 0.28f);
            const float logoGap = logoH > 0.0f ? S(12) : 0.0f;
            const float texts = logoH + logoGap + S(22) + S(22);
            // Onde o botão não cabe inteiro, fica só o Recarregar da barra.
            const bool retry = failed && texts + S(40) + S(12) <= s.height;
            const float total = texts + (retry ? S(40) : 0.0f);
            const float cx = (a.x + b.x) * 0.5f;
            float y = a.y + std::max(S(6), (s.height - total) * 0.5f);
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
            if (retry) {
                ImGui::PushID(s.id.c_str());
                const float w = buttonWidth(tr("common.retry"));
                ImGui::SetCursorScreenPos(ImVec2(std::floor(cx - w * 0.5f), std::floor(y + S(10))));
                if (button(tr("common.retry"), ButtonStyle::Secondary, w, S(30))) m_player->reload(s.id);
                onButton |= ImGui::IsItemHovered();
                ImGui::PopID();
            }
            dl->PopClipRect();
        }
        if (s.selected && m_player->layout() == Layout::Grid) {
            // Quatro faixas de pixels inteiros, encostadas no vídeo.
            const ImVec2 o(a.x - ring, a.y - ring), e(b.x + ring, b.y + ring);
            dl->AddRectFilled(o, ImVec2(e.x, a.y), col::kRing);
            dl->AddRectFilled(ImVec2(o.x, b.y), e, col::kRing);
            dl->AddRectFilled(ImVec2(o.x, a.y), ImVec2(a.x, b.y), col::kRing);
            dl->AddRectFilled(ImVec2(b.x, a.y), ImVec2(e.x, b.y), col::kRing);
        }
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
            if (!m_player->cellAt(cursor.x, cursor.y).empty())
                setVolume(m_player->volume() + static_cast<int>(std::lround(wheel * 5.0f)));
    }
    if (!m_modalOpen && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        if (full) setFullscreen("");
        else if (m_player->layout() == Layout::Tabs) m_player->setLayout(Layout::Grid);
    }
}

// Nome do canal selecionado, som e as ações sobre ele. Desenhada na própria janela, sempre
// fora da área dos vídeos (em tela cheia, sobre a faixa recortada por cutVideo).
void MainView::drawControlBar(const std::vector<Status>& status, ImVec2 size) {
    if (status.empty()) return;
    const std::string selected = m_player->selectedId();
    const auto it = std::find_if(status.begin(), status.end(), [&](const Status& s) { return s.id == selected; });
    const Status& cur = it != status.end() ? *it : status.front();
    const bool full = !m_fsId.empty();

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, full ? 0.0f : S(6));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImGui::ColorConvertU32ToFloat4(col::kPanel));
    ImGui::BeginChild("##barra", size, ImGuiChildFlags_AlwaysUseWindowPadding, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 o = ImGui::GetWindowPos();
    const float btn = S(36), cy = o.y + size.y * 0.5f, top = std::floor(cy - btn * 0.5f);
    const float sliderW = S(size.x < S(700) ? 100.0f : 140.0f);
    const float actions = o.x + size.x - S(8) - btn * 4 - S(12);          // legendas, recarregar, tela cheia, fechar
    const float number = actions - S(16) - S(34), slider = number - S(10) - sliderW, sound = slider - S(10) - btn;

    // A dica fica dentro da barra, à esquerda do grupo: acima dela o vídeo a cobriria.
    auto tip = [&](float x, const char* text) {
        if (!ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) return;
        ImGui::SetNextWindowPos(ImVec2(x - S(6), cy), ImGuiCond_Always, ImVec2(1.0f, 0.5f));
        tooltip(text);
    };
    auto action = [&](const char* id, Icon icon, float x, float tipX, const char* text) {
        ImGui::SetCursorScreenPos(ImVec2(std::floor(x), top));
        const bool pressed = iconButton(id, icon, btn, btn);
        tip(tipX, text);
        return pressed;
    };

    const float nameX = o.x + S(16), nameW = sound - S(16) - nameX;
    ImFont* f = fonts().medium;
    const std::string name = splitChannelName(cur.name).name;
    drawTextFit(dl, f, ImVec2(nameX, std::floor(cy - f->FontSize * 0.5f - S(1))), nameW, col::kText, name.c_str());

    const bool muted = m_player->muted();
    if (action("som", muted ? Icon::VolumeMute : Icon::Volume, sound, sound, tr(muted ? "player.unmute" : "player.mute")))
        m_player->setMuted(!muted);

    // Volume: clicar ou arrastar; a roda também vale sobre a barra.
    ImGui::SetCursorScreenPos(ImVec2(slider - S(7), top));
    ImGui::InvisibleButton("volume", ImVec2(sliderW + S(14), btn));
    const bool held = ImGui::IsItemActive(), hot = held || ImGui::IsItemHovered();
    if (hot) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    if (held) setVolume(static_cast<int>(std::lround((ImGui::GetMousePos().x - slider) / sliderW * 100.0f)));
    if (const float wheel = ImGui::GetIO().MouseWheel; wheel != 0.0f && ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem))
        setVolume(m_player->volume() + static_cast<int>(std::lround(wheel * 5.0f)));
    const int volume = std::clamp(m_player->volume(), 0, 100);
    const float knob = slider + sliderW * volume / 100.0f, half = S(2);
    const bool silent = m_player->muted();
    dl->AddRectFilled(ImVec2(slider, cy - half), ImVec2(slider + sliderW, cy + half), col::kFieldBorder, half);
    if (volume > 0) dl->AddRectFilled(ImVec2(slider, cy - half), ImVec2(knob, cy + half), silent ? col::kTextDim : col::kAccentHover, half);
    dl->AddCircleFilled(ImVec2(knob, cy), S(hot ? 7.0f : 6.0f), silent ? col::kTextDim : col::kText, 24);
    ImFont* sf = fonts().regular;
    dl->AddText(sf, sf->FontSize, ImVec2(number, std::floor(cy - sf->FontSize * 0.5f - S(1))), silent ? col::kTextDim : col::kText, std::to_string(volume).c_str());

    const float line = std::floor(actions - S(8));
    dl->AddRectFilled(ImVec2(line, cy - S(12)), ImVec2(line + 1.0f, cy + S(12)), col::kBorder);
    const bool subs = subtitlesOn();
    if (subs) dl->AddRectFilled(ImVec2(std::floor(actions), top), ImVec2(std::floor(actions) + btn, top + btn), col::kAccent, S(6));
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * (subtitlesMissing() ? 0.4f : 1.0f));   // sem o pacote: apagado, e o clique explica
    const bool toggleSubs = action("legendas", subs ? Icon::Captions : Icon::CaptionsOff, actions, line, tr(subs ? "player.subs_off" : "player.subs_on"));
    ImGui::PopStyleVar();
    const bool reload = action("recarregar", Icon::Reload, actions + btn + S(4), line, tr("player.reload"));
    const bool screen = action("cheia", full ? Icon::FullscreenExit : Icon::Fullscreen, actions + (btn + S(4)) * 2, line,
                               tr(full ? "player.fullscreen_exit" : "player.fullscreen"));
    const bool close = action("fechar", Icon::Close, actions + (btn + S(4)) * 3, line, tr("channel.close"));
    ImGui::EndChild();

    const std::string id = cur.id;
    if (toggleSubs) setSubtitles(!subs);
    if (reload) m_player->reload(id);
    if (screen) setFullscreen(full ? "" : id);
    if (close) m_player->close(id);
}

void MainView::drawFullscreen(const std::vector<Status>& status) {
    const ImVec2 avail = ImGui::GetContentRegionAvail(), mouse = ImGui::GetMousePos();
    const float barH = S(kBarHeight);
    const bool valid = ImGui::IsMousePosValid(&mouse);
    if (valid && std::fabs(mouse.x - m_fsMouse.x) + std::fabs(mouse.y - m_fsMouse.y) > 1.0f) {
        m_fsMouse = mouse;
        m_fsBarUntil = ImGui::GetTime() + 2.5;
    }
    // O mesmo pela posição real: a barra aparece ainda que as mensagens do mouse não cheguem.
    const HWND window = static_cast<HWND>(m_app.nativeWindowHandle());
    if (POINT p{}; realCursor(window, p) && std::abs(p.x - m_fsCursor[0]) + std::abs(p.y - m_fsCursor[1]) > 1) {
        m_fsCursor[0] = p.x;
        m_fsCursor[1] = p.y;
        m_fsBarUntil = ImGui::GetTime() + 2.5;
        // E os botões precisam saber onde ele está.
        if (ScreenToClient(window, &p)) ImGui::GetIO().AddMousePosEvent(static_cast<float>(p.x), static_cast<float>(p.y));
    }
    // Arrastando o volume ela não some, mesmo com a mão parada.
    if (ImGui::IsMouseDown(ImGuiMouseButton_Left) || ImGui::GetIO().MouseWheel != 0.0f) m_fsBarUntil = std::max(m_fsBarUntil, ImGui::GetTime() + 1.5);
    const bool bar = ImGui::GetTime() < m_fsBarUntil;

    ImGui::BeginChild("##cheia", avail);
    drawVideoArea(status, avail);
    if (bar && !m_fsId.empty()) {
        ImGui::SetCursorPos(ImVec2(0.0f, avail.y - barH));
        drawControlBar(status, ImVec2(avail.x, barH));
    }
    syncSubtitles(status);
    if (!m_fsId.empty() && (subtitlesOn() || *decoderNotice())) {   // sobe quando a barra aparece
        const ImVec2 o = ImGui::GetWindowPos(), end(o.x + avail.x, o.y + avail.y);
        m_subtitleView.drawOverlay(o, end, bar ? end.y - barH - S(12) : end.y - avail.y * 0.05f);
    }
    ImGui::EndChild();
    if (!m_fsId.empty()) cutVideo(m_fsId, bar ? static_cast<int>(barH) : 0);
}

// A janela nativa do vídeo cobre o que o ImGui desenha: sem a faixa de baixo, a barra
// aparece embaixo dela, na própria janela, e recebe o mouse como o resto da tela.
void MainView::cutVideo(const std::string& id, int bottom) {
    Cut want;
    RECT r{};
    if (const HWND h = bottom > 0 ? static_cast<HWND>(m_player->hwndOf(id)) : nullptr; h && GetClientRect(h, &r) && r.bottom > bottom) want = {h, r.right, r.bottom, bottom};
    if (want == m_cut) return;
    const HWND old = static_cast<HWND>(m_cut.hwnd);
    if (old && old != want.hwnd && IsWindow(old) && GetParent(old) == static_cast<HWND>(m_app.nativeWindowHandle()))
        SetWindowRgn(old, nullptr, TRUE);
    if (want.hwnd) {
        HRGN region = CreateRectRgn(0, 0, want.w, want.h - want.bottom);
        if (!SetWindowRgn(static_cast<HWND>(want.hwnd), region, TRUE)) DeleteObject(region);
    }
    m_cut = want;
}

// Um volume só, para todos os canais. Mexer nele tira do mudo. Grava 1 s depois da última mudança.
void MainView::setVolume(int volume) {
    volume = std::clamp(volume, 0, 100);
    if (volume == m_player->volume()) return;
    m_player->setMuted(false);
    m_player->setVolume(volume);
    m_settings.volume = volume;
    m_saveAt = ImGui::GetTime() + 1.0;
}

// Janela sem bordas no monitor atual, só com esse canal; "" volta ao que era.
void MainView::setFullscreen(const std::string& id) {
    if (id.empty()) {
        if (m_fsId.empty()) return;
        m_fsId.clear();
        cutVideo("", 0);
        m_player->setLayout(m_fsPrevLayout);
        m_app.setWindowFullscreen(false);
        return;
    }
    if (!m_player->isOpen(id)) return;
    if (m_fsId.empty()) m_fsPrevLayout = m_player->layout();
    m_fsId = id;
    m_fsMouse = ImGui::GetMousePos();
    if (POINT p{}; realCursor(static_cast<HWND>(m_app.nativeWindowHandle()), p)) { m_fsCursor[0] = p.x; m_fsCursor[1] = p.y; }
    m_fsBarUntil = 0.0;
    m_player->select(id);
    m_player->setLayout(Layout::Tabs);
    goTo(Section::Player);
    m_app.setWindowFullscreen(true);
}

// ---------------------------------------------------------------------------
// Legendas automáticas
// ---------------------------------------------------------------------------
i18n::Lang MainView::subtitleLanguage() const {
    i18n::Lang lang = i18n::language();
    i18n::fromCode(m_settings.subtitleLanguage, lang);
    return lang;
}

bool MainView::subtitlesMissing() const {
    return !m_subtitles->installed();
}

bool MainView::subtitlesOn() const { return m_settings.subtitles && !subtitlesMissing(); }

// Os modelos de fala da placa de vídeo precisam dela livre: com eles, os vídeos ficam no processador.
// O TinyASR ouve no processador, e vale a escolha da Config; se ele falhar, o padrão assume (active).
bool MainView::videosOnCpu() const {
    return m_settings.decoder == 1 || (subtitlesOn() && !m_subtitles->tiny().active);
}

// A troca reabre os canais: cliques seguidos esperam a última escolha, e o aviso só aparece com a troca feita.
void MainView::updateDecoder(bool byHand) {
    using Decoder = player::MultiPlayer::Decoder;
    const bool cpu = videosOnCpu(), subs = subtitlesOn();
    const Decoder decoder = cpu ? Decoder::Cpu : Decoder::Gpu;
    if (m_player->decoder() != decoder && !byHand) {
        if (m_decoderAt < 0.0) m_decoderAt = ImGui::GetTime() + 0.5;
        if (ImGui::GetTime() < m_decoderAt) return;
        const bool toggled = subs != m_decoderSubs;
        m_notice = cpu ? (toggled ? Notice::ToCpu : Notice::ModelCpu) : (toggled ? Notice::ToGpu : Notice::ModelGpu);
        m_noticeUntil = 0.0;
    }
    m_player->setDecoder(decoder);
    m_decoderAt = -1.0;
    m_decoderSubs = subs;
}

const char* MainView::decoderNotice() {
    if (m_notice == Notice::None) return "";
    if (m_noticeUntil == 0.0) m_noticeUntil = ImGui::GetTime() + (m_notice == Notice::ToGpu ? 3.0 : 6.0);
    if (ImGui::GetTime() >= m_noticeUntil) m_notice = Notice::None;
    switch (m_notice) {
        case Notice::ToCpu:    return tr("subs.video_cpu");
        case Notice::ToGpu:    return tr("subs.video_gpu");
        case Notice::ModelCpu: return tr("subs.model_cpu");
        case Notice::ModelGpu: return tr("subs.model_gpu");
        default:               return "";
    }
}

// Conta ao motor o que mudou e atualiza o texto da tela. Sem canais, o motor descansa.
void MainView::syncSubtitles(const std::vector<Status>& status) {
    m_subtitleModels.tick(*m_subtitles);
    updateDecoder();
    const std::string id = status.empty() || !subtitlesOn() ? std::string() : m_player->selectedId();
    if (const int lang = static_cast<int>(subtitleLanguage()); lang != m_subtitleSent) {
        m_subtitleSent = lang;
        m_subtitles->setTargetLanguage(i18n::code(subtitleLanguage()));
    }
    // O serviço lê o som do canal selecionado e percebe a troca sozinho.
    // Liga junto com a troca dos vídeos para o processador: esperar a placa ficar livre, com muitos
    // canais, atrasaria a legenda em meio minuto. A pausa é só a dos cliques seguidos (updateDecoder).
    // Com o TinyASR escolhido não há o que esperar: ligar o faz tentar de novo, mesmo que tenha falhado antes.
    const bool waiting = !id.empty() && !m_subtitles->enabled() && videosOnCpu() && !m_subtitles->tiny().inUse && m_player->decoder() == player::MultiPlayer::Decoder::Gpu;
    if (const bool run = !id.empty() && !waiting; run != m_subtitles->enabled()) {
        m_player->setAudioTap(run);
        m_subtitles->setEnabled(run);
    }
    const auto it = std::find_if(status.begin(), status.end(), [&](const Status& s) { return s.id == id; });
    using Service = subtitles::SubtitleService;
    // Em tela cheia não há a barra de cima: o aviso usa o lugar da legenda.
    std::string notice = m_fsId.empty() ? "" : decoderNotice();
    if (notice.empty() && !id.empty()) notice = SubtitleSpeech::notice(m_subtitles->tiny());
    const Service::Status state = waiting ? Service::Status{Service::State::Preparing, {}} : m_subtitles->status();
    m_subtitleView.update(state, m_subtitles->caption(), id, it != status.end() && it->state == VlcState::Playing,
                          m_subtitles->stats().behind, notice.c_str());
}

void MainView::setSubtitles(bool on) {
    if (on && subtitlesMissing()) { m_askInstall = true; return; }
    if (m_settings.subtitles == on) return;
    m_settings.subtitles = on;
    saveSettings();
}

// O pacote vem pelo instalador: o app só diz como conseguir.
void MainView::drawSubtitleDialog() {
    if (m_askInstall) ImGui::OpenPopup("legendas-instalar");
    m_askInstall = false;
    if (!beginDialog("legendas-instalar", std::min(S(480), ImGui::GetMainViewport()->Size.x - S(32)))) return;
    title(tr("subs.missing_title"));
    ImGui::Dummy(ImVec2(0, S(4)));
    textWrapped(tr("subs.missing_text"), col::kTextDim);
    ImGui::Dummy(ImVec2(0, S(8)));
    if (button(tr("common.got_it"), ButtonStyle::Primary, 0.0f, S(36)) || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

void MainView::drawSubtitleConfig() {
    hint(tr("subs.hint"));
    const bool missing = subtitlesMissing();
    if (missing) {
        ImGui::Dummy(ImVec2(0, 0));
        ImGui::TextUnformatted(tr("subs.missing_title"));
        hint(tr("subs.missing_text"));
        ImGui::Dummy(ImVec2(0, 0));
    }
    const ImVec2 from = ImGui::GetCursorScreenPos();
    const float width = ImGui::GetContentRegionAvail().x;
    ImGui::BeginDisabled(missing);
    const char* modes[] = {tr("subs.off"), tr("subs.on")};
    int on = m_settings.subtitles && !missing ? 1 : 0;
    if (segmented("legendas", modes, 2, &on)) setSubtitles(on == 1);
    ImGui::Dummy(ImVec2(0, 0));
    ImGui::TextUnformatted(tr("subs.target"));
    constexpr int kLangs = static_cast<int>(i18n::Lang::Count);
    const char* names[kLangs];
    for (int i = 0; i < kLangs; ++i) names[i] = i18n::nativeName(static_cast<i18n::Lang>(i));
    int lang = static_cast<int>(subtitleLanguage());
    if (dropdown("legendas-idioma", names, kLangs, &lang, S(280))) {
        m_settings.subtitleLanguage = i18n::code(static_cast<i18n::Lang>(lang));
        saveSettings();
    }
    ImGui::Dummy(ImVec2(0, 0));
    if (m_subtitleLook.draw(m_settings.subtitleStyle)) {
        m_subtitleView.setStyle(m_settings.subtitleStyle);
        saveSettings();
    }
    m_subtitleCapture.draw(*m_subtitles);
    m_subtitleModels.draw(*m_subtitles, m_app);
    ImGui::EndDisabled();
    // Os controles do tema não esmaecem sozinhos: um véu da cor do cartão faz isso.
    if (missing) ImGui::GetWindowDrawList()->AddRectFilled(from, ImVec2(from.x + width, ImGui::GetItemRectMax().y + 1), (col::kCard & ~IM_COL32_A_MASK) | IM_COL32(0, 0, 0, 150));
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
        hint(tr("config.decoder_subs"));
        if (playback) {
            applyPlayback();
            changed = true;
        }
    });

    group(tr("subs.title"), [&] { drawSubtitleConfig(); });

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
    updateDecoder(true);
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
            m_settings.volume = std::clamp(number("volume", 80), 0, 100);
            m_settings.maxThumbs = std::clamp(number("maxThumbs", 0), 0, 32);
            m_settings.userAgent = word("userAgent");
            m_settings.language = word("language");
            m_settings.subtitles = word("subtitles") == "on";
            m_settings.subtitleLanguage = word("subtitleLanguage");
            if (const auto it = j.find("subtitleStyle"); it != j.end() && it->is_object()) {
                const auto pick = [&](const char* key, const auto& names, int fallback) {
                    const auto v = it->find(key);
                    return v != it->end() && v->is_string() ? SubtitleStyle::indexOf(names, v->template get<std::string>(), fallback) : fallback;
                };
                SubtitleStyle& style = m_settings.subtitleStyle;
                style.font = pick("font", SubtitleStyle::kFonts, style.font);
                style.size = pick("size", SubtitleStyle::kSizes, style.size);
                style.color = pick("color", SubtitleStyle::kColors, style.color);
                style.background = pick("background", SubtitleStyle::kBackgrounds, style.background);
                if (const auto bold = it->find("bold"); bold != it->end() && bold->is_boolean()) style.bold = bold->get<bool>();
            }
            // Versão 2: o limite antigo (padrão baixo) deixava as miniaturas lentas.
            if (number("configVersion", 1) < 2) {
                m_settings.maxThumbs = 0;
                migrated = true;
            }
        } catch (const std::exception& e) {
            LOG_W(std::string("config.json inválido, usando os padrões: ") + e.what());
        }
    }
    m_subtitleView.setStyle(m_settings.subtitleStyle);
    applyLanguage();
    m_state.defaultUserAgent = m_settings.userAgent;
    m_player->setLayout(m_settings.layout == 1 ? Layout::Tabs : Layout::Grid);
    m_player->setVolume(m_settings.volume);
    applyPlayback();   // com as legendas já ligadas, os canais abrem direto no processador
    if (videosOnCpu() && m_settings.decoder == 0) m_notice = Notice::ToCpu;
    Thumbnails::get().setMaxConcurrent(m_settings.maxThumbs);
    if (migrated) saveSettings();
}

void MainView::saveSettings() const {
    const SubtitleStyle& style = m_settings.subtitleStyle;
    const nlohmann::json j{{"configVersion", kConfigVersion},
                           {"layout", m_settings.layout},
                           {"gridQuality", m_settings.gridQuality == 2 ? "high" : m_settings.gridQuality == 1 ? "medium" : "low"},
                           {"decoder", m_settings.decoder == 1 ? "cpu" : "gpu"},
                           {"volume", m_settings.volume},
                           {"maxThumbs", m_settings.maxThumbs},
                           {"userAgent", m_settings.userAgent},
                           {"language", m_settings.language},
                           {"subtitles", m_settings.subtitles ? "on" : "off"},
                           {"subtitleLanguage", m_settings.subtitleLanguage},
                           {"subtitleStyle", {{"font", style.family()},
                                              {"bold", style.bold},
                                              {"size", SubtitleStyle::kSizes[style.size]},
                                              {"color", SubtitleStyle::kColors[style.color]},
                                              {"background", SubtitleStyle::kBackgrounds[style.background]}}}};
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
            if (c.kind.empty() || c.kind == "wheel" || c.kind == "real") {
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
            io.AddKeyEvent(k == "esc" ? ImGuiKey_Escape : k == "enter" ? ImGuiKey_Enter : k == "up" ? ImGuiKey_UpArrow : k == "down" ? ImGuiKey_DownArrow
                                      : static_cast<ImGuiKey>(ImGuiKey_A + (k.empty() ? 0 : k[0] - 'a')), down);
        } else if (c.kind == "text") {
            if (c.step == 0) io.AddInputCharactersUTF8(c.arg.c_str());
        } else if (c.kind == "real") {
            g_fakeCursorOn = true;
            g_fakeCursor = {static_cast<LONG>(c.x), static_cast<LONG>(c.y)};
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
            openChannel(m_ctx, pl->channels[i]);
        }
        if (silent) m_player->setMuted(true);
    }
    if (selectN > 0 && !selected && frames > 5) { selected = true; m_browser.selectFirst(selectN); }
    if (check && !checked) { checked = true; startCheck(m_ctx, pl->id); }
}

} // namespace dfiptv::ui
