#include "ui/MainView.h"
#include "ui/Theme.h"
#include "ui/Thumbnails.h"
#include "ui/CellOverlay.h"
#include "ui/TextureCache.h"
#include "app/App.h"
#include "core/Util.h"
#include "core/Log.h"

#include <imgui.h>
#include <nlohmann/json.hpp>

#include <windows.h>
#include <shellapi.h>
#include <string>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <vector>

namespace dfiptv::ui {

namespace {
constexpr float kMenuW = 190.0f;
constexpr float kTabW = 170.0f;
bool g_debugLogClicks = false;       // --test-log-clicks: registra cliques e células no log

// Texto de estado de uma célula sem vídeo (ver player::VlcPlayer::State).
std::string statusTextFor(const player::MultiPlayer::Status& s) {
    using S = player::VlcPlayer::State;
    if (s.reconnects > 0 && s.state != S::Playing)
        return "reconectando (" + std::to_string(s.reconnects) + ")";
    switch (s.state) {
        case S::Idle:
        case S::Opening:
        case S::Buffering: return "conectando...";
        case S::Playing:   return s.type == models::ChannelType::Radio ? "tocando" : "ao vivo";
        case S::Paused:    return "pausado";
        case S::Stopped:
        case S::Ended:     return "parado";
        case S::Error:     return s.error.empty() ? std::string("erro") : s.error;
    }
    return "";
}

std::string settingsPath() { return util::appDataDir() + "\\config.json"; }

bool hasArg(const wchar_t* name) {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    bool found = false;
    if (argv) {
        for (int i = 1; i < argc; ++i)
            if (std::wstring(argv[i]) == name) found = true;
        LocalFree(argv);
    }
    return found;
}

// Valor que segue um argumento da linha de comando (vazio se ausente).
std::string argValue(const wchar_t* name) {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::string out;
    if (argv) {
        for (int i = 1; i + 1 < argc; ++i) {
            if (std::wstring(argv[i]) == name) { out = util::narrow(argv[i + 1]); break; }
        }
        LocalFree(argv);
    }
    return out;
}
} // namespace

MainView::MainView(App& app)
    : m_app(app),
      m_player(std::make_unique<player::MultiPlayer>(app.nativeWindowHandle())),
      m_ctx{app, m_state, *m_player} {
    m_overlay = std::make_unique<CellOverlay>(app.nativeWindowHandle());
    m_overlay->setCallback([this](CellOverlay::Action a, const std::string& id, int v) { onOverlayAction(a, id, v); });
    m_state.playlists.load();
    m_state.favorites.load();
    loadSettings();
    // Duplo clique: usa o tempo de duplo clique configurado no Windows.
    ImGui::GetIO().MouseDoubleClickTime = static_cast<float>(GetDoubleClickTime()) / 1000.0f;
    g_debugLogClicks = hasArg(L"--test-log-clicks");

    // Recarrega os canais de cada playlist salva, em segundo plano.
    std::vector<std::string> ids;
    for (const auto& pl : m_state.playlists.all()) ids.push_back(pl.id);
    for (const auto& id : ids) reloadPlaylist(m_ctx, id);
    if (!ids.empty()) m_state.activePlaylistId = ids.front();

    // Modo de teste: --auto-scroll rola a grade sozinha.
    g_debugAutoScroll = hasArg(L"--auto-scroll");

    // Modo de teste: --test-section player|playlists|favorites|config troca a seção ao iniciar.
    const std::string testSection = argValue(L"--test-section");
    if (testSection == "player") m_section = Section::Player;
    else if (testSection == "favorites") m_section = Section::Favorites;
    else if (testSection == "config") m_section = Section::Config;

    // Modos de teste (sem clique):
    //   --add-playlist <url>   mesmo caminho do diálogo (addFromSource), sempre adiciona;
    //   --open-playlist <url>  reaproveita a playlist se já existir e abre.
    // Ambos abrem a tela da playlist, como o usuário faria após adicionar.
    const std::string addUrl = argValue(L"--add-playlist");
    const std::string openUrl = argValue(L"--open-playlist");
    if (!addUrl.empty() || !openUrl.empty()) {
        std::string id;
        if (!addUrl.empty()) {
            id = m_playlists.addFromSource(addUrl, "debug", models::ChannelType::Tv);
        } else {
            for (const auto& pl : m_state.playlists.all())
                if (pl.source == openUrl) id = pl.id;
            if (id.empty()) id = m_playlists.addFromSource(openUrl, "debug", models::ChannelType::Tv);
        }
        if (!id.empty()) {
            m_state.activePlaylistId = id;
            m_openPlaylistId = id;
            if (testSection.empty()) m_section = Section::Playlists;
        }
    }
}

void MainView::draw() {
    // Modo de teste: --test-open-first abre o primeiro canal; --test-open-n N abre os N primeiros.
    static bool testOpenDone = false;
    const std::string testN = argValue(L"--test-open-n");
    const int testCount = testN.empty() ? (hasArg(L"--test-open-first") ? 1 : 0) : std::atoi(testN.c_str());
    if (!testOpenDone && testCount > 0) {
        if (const models::Playlist* pl = m_state.activePlaylist()) {
            if (!pl->channels.empty()) {
                for (int i = 0; i < testCount && i < static_cast<int>(pl->channels.size()); ++i)
                    m_player->open(pl->channels[static_cast<std::size_t>(i)]);
                testOpenDone = true;
            }
        }
    }

    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const float gap = ImGui::GetStyle().ItemSpacing.x;

    // Tela cheia de um canal: só o vídeo, sem menu nem seções.
    if (!m_fsId.empty() && !m_player->isOpen(m_fsId)) exitFullscreen();
    if (!m_fsId.empty()) {
        ImGui::BeginChild("##secao", avail);
        drawPlayerSection();
        ImGui::EndChild();
        m_player->setVisible(true);
        m_player->tick();
        return;
    }

    ImGui::BeginChild("##menu", ImVec2(kMenuW, avail.y), ImGuiChildFlags_Borders);
    drawSidebar();
    ImGui::EndChild();

    ImGui::SameLine(0.0f, gap);
    ImGui::BeginChild("##secao", ImVec2(avail.x - kMenuW - gap, avail.y));
    // Fora da seção Player, o áudio continua: barrinha para voltar ao Player.
    const std::size_t playing = m_player->count();
    if (m_section != Section::Player && playing > 0) {
        const std::string msg = "Tocando: " + std::to_string(playing) + " canal(is) - ir para o Player";
        if (primaryButton(msg.c_str(), -1.0f, 30.0f)) m_section = Section::Player;
        ImGui::Spacing();
    }
    switch (m_section) {
        case Section::Playlists: drawPlaylistsSection(); break;
        case Section::Player:    drawPlayerSection();    break;
        case Section::Favorites: {
            bool wantPlayer = false;
            m_favorites.draw(wantPlayer);
            if (wantPlayer) m_section = Section::Player;
            break;
        }
        case Section::Config:    drawConfigSection();    break;
    }
    // Modal aberto (ex.: remover playlist): as janelas nativas do player ficam por
    // cima do ImGui, então ele precisa ficar escondido enquanto o modal existir.
    m_modalOpen = ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId);
    ImGui::EndChild();

    // Depois do layout: tick aplica a posição (place) feita em drawPlayers.
    // Janelas nativas do vídeo ficam por cima do ImGui: só aparecem na seção Player
    // e sem pop-up modal aberto. Fora disso, o áudio segue e a barra avisa.
    m_player->setVisible(m_section == Section::Player && !m_modalOpen);
    m_player->tick();
}

void MainView::drawSidebar() {
    auto item = [&](const char* label, Icon icon, Section s) {
        const ButtonStyle style = m_section == s ? ButtonStyle::Primary : ButtonStyle::Ghost;
        if (iconTextButton(label, icon, kMenuW - 20.0f, 40.0f, style)) m_section = s;
    };
    hint("DF IPTV");
    ImGui::Spacing();
    item("Playlists", Icon::Tabs, Section::Playlists);
    item("Player", Icon::Grid, Section::Player);
    item("Favoritos", Icon::Following, Section::Favorites);
    item("Config", Icon::Settings, Section::Config);
}

void MainView::drawPlaylistsSection() {
    // Sem playlist aberta: lista (adicionar/renomear/recarregar/remover) e "Abrir".
    if (m_openPlaylistId.empty() || !m_state.playlists.find(m_openPlaylistId)) {
        m_openPlaylistId.clear();
        const std::string opened = m_playlists.draw();
        if (!opened.empty()) {
            m_openPlaylistId = opened;
            m_state.activePlaylistId = opened;
        }
        return;
    }
    // Playlist aberta: categorias + grade de cards.
    bool back = false, goPlayer = false;
    m_browser.draw(back, goPlayer);
    if (back) m_openPlaylistId.clear();
    if (goPlayer) m_section = Section::Player;
}

void MainView::drawPlayerSection() {
    if (m_player->count() == 0) {
        hint("Nenhum canal aberto. Abra canais em Playlists ou Favoritos.");
        m_player->place(0, 0, 0, 0);
        return;
    }
    drawPlayers();
}

void MainView::drawPlayers() {
    using Layout = player::MultiPlayer::Layout;
    const bool grid = m_player->layout() == Layout::Grid;
    // Alternador de layout (como no DFTwitch): grade mostra vários ao mesmo tempo; abas, um por vez.
    if (ghostButton(grid ? "Grade (vários ao mesmo tempo)" : "Abas", grid ? 240.0f : 90.0f)) {
        // Só muda o layout da sessão; o padrão inicial fica em Config.
        m_player->setLayout(grid ? Layout::Tabs : Layout::Grid);
    }
    ImGui::SameLine();
    const std::string count = std::to_string(m_player->count()) + " aberto(s)";
    hint(count.c_str());

    // Faixa de abas: uma por canal aberto (selecionar = áudio; X = fechar).
    const std::vector<player::MultiPlayer::Status> status = m_player->status();
    std::vector<std::string> toClose;
    std::string toSelect;
    for (const auto& s : status) {
        bool closeReq = false;
        if (watchTab(("##tab_" + s.id).c_str(), s.name.c_str(), s.selected,
                     s.type == models::ChannelType::Tv, &closeReq, kTabW))
            toSelect = s.id;
        if (closeReq) toClose.push_back(s.id);
        if (ImGui::GetContentRegionAvail().x > kTabW + 8.0f) ImGui::SameLine();
    }
    ImGui::NewLine();
    for (const auto& id : toClose) m_player->close(id);
    if (!toSelect.empty()) m_player->select(toSelect);

    if (!m_player->lastError().empty())
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(col::kError), "%s", m_player->lastError().c_str());

    // Área de vídeo: place() usa coordenadas da janela; ImGui usa a tela.
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const ImVec2 sz = ImGui::GetContentRegionAvail();
    const ImVec2 vp = ImGui::GetMainViewport()->Pos;
    // A área de vídeo ocupa a seção toda: a barra de controles é uma janela própria.
    const float videoH = sz.y;
    if (sz.x > 1.0f && videoH > 1.0f)
        m_player->place(static_cast<int>(p.x - vp.x), static_cast<int>(p.y - vp.y),
                        static_cast<int>(sz.x), static_cast<int>(videoH));

    // Diagnóstico (--test-log-clicks): registra as células a cada 2 s, para os testes de clique.
    static int logFrame = 0;
    if (g_debugLogClicks && (++logFrame % 120) == 1) {
        std::string cells;
        for (const auto& s : status)
            cells += " [" + s.id + " " + std::to_string(s.x) + "," + std::to_string(s.y) + " " +
                     std::to_string(s.width) + "x" + std::to_string(s.height) + "]";
        LOG_I("cells vp=" + std::to_string(static_cast<int>(vp.x)) + "," + std::to_string(static_cast<int>(vp.y)) +
              " area=" + std::to_string(static_cast<int>(p.x - vp.x)) + "," + std::to_string(static_cast<int>(p.y - vp.y)) +
              " " + std::to_string(static_cast<int>(sz.x)) + "x" + std::to_string(static_cast<int>(videoH)) + cells);
    }

    // Clique e roda sobre o vídeo: a janela de vídeo fica desabilitada, então o
    // clique cai na janela principal. Coordenadas relativas ao pai, como place().
    {
        const ImVec2 mouse = ImGui::GetMousePos();
        const bool overVideo = mouse.x >= p.x && mouse.x < p.x + sz.x &&
                               mouse.y >= p.y && mouse.y < p.y + videoH;
        if (overVideo && !ImGui::IsAnyItemActive()) {
            // Coordenadas do cursor pelo Win32 (cliente da janela principal), iguais às
            // usadas pelo place(). Se diferirem do ImGui, o log --test-log-clicks mostra.
            POINT cursor{};
            GetCursorPos(&cursor);
            ScreenToClient(static_cast<HWND>(m_app.nativeWindowHandle()), &cursor);
            const int mx = cursor.x;
            const int my = cursor.y;
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                const std::string hit = m_player->handleClick(mx, my);   // mesma origem de place()
                if (g_debugLogClicks) {
                    std::string cells;
                    for (const auto& s : status)
                        cells += " [" + s.name + " " + std::to_string(s.x) + "," + std::to_string(s.y) + " " +
                                 std::to_string(s.width) + "x" + std::to_string(s.height) + "]";
                    LOG_I("click win=" + std::to_string(mx) + "," + std::to_string(my) + " imgui=" + std::to_string(static_cast<int>(mouse.x - vp.x)) + "," + std::to_string(static_cast<int>(mouse.y - vp.y)) + " hit=" + hit + cells);
                }
                // Duplo clique: alterna entre Grade e Abas (com a célula clicada selecionada).
                if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && !hit.empty()) {
                    if (!m_fsId.empty()) exitFullscreen();
                    else m_player->setLayout(m_player->layout() == Layout::Grid ? Layout::Tabs : Layout::Grid);
                }
            }
            const float wheel = ImGui::GetIO().MouseWheel;
            if (wheel != 0.0f) m_player->handleWheel(mx, my, static_cast<int>(wheel * 120.0f), 5);
        }
        // Esc volta da visão de uma célula (Abas) para a Grade.
        if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            if (!m_fsId.empty()) exitFullscreen();
            else if (m_player->layout() == Layout::Tabs) m_player->setLayout(Layout::Grid);
        }
    }

    // Célula sem vídeo (rádio, conectando, erro): nome, logo e estado no lugar do vídeo.
    ImDrawList* dl = ImGui::GetWindowDrawList();
    for (const auto& s : status) {
        if (s.hasVideo || s.width <= 0 || s.height <= 0) continue;
        const ImVec2 a(vp.x + s.x, vp.y + s.y);
        const ImVec2 b(a.x + s.width, a.y + s.height);
        dl->AddRectFilled(a, b, col::kPanel);
        int lw = 0, lh = 0;
        const ImTextureID lt = s.logo.empty() ? ImTextureID{} : TextureCache::get().texture(s.logo, &lw, &lh);
        const float cx = (a.x + b.x) * 0.5f, cy = (a.y + b.y) * 0.5f - 16.0f;
        if (lt && lw > 0 && lh > 0) {
            const float sc = std::min(96.0f / lw, 96.0f / lh);
            const float dw = lw * sc, dh = lh * sc;
            dl->AddImage(lt, ImVec2(cx - dw * 0.5f, cy - dh * 0.5f), ImVec2(cx + dw * 0.5f, cy + dh * 0.5f));
        }
        dl->AddText(ImVec2(a.x + 10.0f, a.y + 10.0f), col::kText, s.name.c_str());
        dl->AddText(ImVec2(a.x + 10.0f, a.y + 30.0f), s.state == player::VlcPlayer::State::Error ? col::kError : col::kTextDim,
                    statusTextFor(s).c_str());
    }

    // Controles de cada célula: barra em janela própria (CellOverlay), por cima da
    // parte de baixo da célula, aparecendo com o mouse e sumindo com fade.
    updateOverlay(status, vp);
}

// Decide qual barra mostrar: a célula sob o mouse (ou a barra, enquanto o mouse
// estiver nela). Some com fade 1,5 s depois que o mouse sai, ou fora do Player.
void MainView::updateOverlay(const std::vector<player::MultiPlayer::Status>& status, ImVec2 vp) {
    const unsigned long long now = GetTickCount64();
    const ImVec2 mouse = ImGui::GetMousePos();
    for (const auto& s : status) {
        if (s.width <= 0 || s.height <= 0) continue;
        if (mouse.x >= vp.x + s.x && mouse.x < vp.x + s.x + s.width &&
            mouse.y >= vp.y + s.y && mouse.y < vp.y + s.y + s.height) {
            m_overlayId = s.id;
            m_lastHover = now;
        }
    }
    // Modo de teste (--test-overlay): mantém a barra da primeira célula, sem mouse.
    static const bool forceOverlay = hasArg(L"--test-overlay");
    if (forceOverlay && m_overlayId.empty() && !status.empty()) m_overlayId = status.front().id;
    if (forceOverlay) m_lastHover = now;
    const bool keep = (now - m_lastHover < 1500) || (m_overlay->idleMs() < 1500);
    const bool active = m_section == Section::Player && !m_modalOpen && !IsIconic(static_cast<HWND>(m_app.nativeWindowHandle()));
    const player::MultiPlayer::Status* cur = nullptr;
    for (const auto& s : status)
        if (s.id == m_overlayId) cur = &s;
    if (!active || !keep || !cur || cur->width <= 0) {
        if (!active) m_overlay->hideNow();
        else m_overlay->hide();
        return;
    }
    CellOverlay::State st;
    st.id = cur->id;
    st.name = cur->name;
    st.volume = cur->volume;
    st.selected = cur->selected;
    st.muted = m_player->muted(cur->id);
    st.fullscreen = m_fsId == cur->id;
    m_overlay->show(st, cur->x, cur->y + cur->height - 40, cur->width, 40);
}

void MainView::onOverlayAction(CellOverlay::Action action, const std::string& id, int value) {
    switch (action) {
        case CellOverlay::Action::Audio:
            if (!m_player->isOpen(id)) return;
            if (m_player->selectedId() != id) {
                m_player->select(id);
                m_player->setMuted(id, false);
            } else {
                m_player->setMuted(id, !m_player->muted(id));
            }
            break;
        case CellOverlay::Action::Volume:
            m_player->setVolume(id, value);
            break;
        case CellOverlay::Action::Reload:
            if (const models::Channel* ch = m_state.findChannel(id)) m_player->open(*ch);
            break;
        case CellOverlay::Action::Fullscreen:
            if (m_fsId == id) exitFullscreen();
            else enterFullscreen(id);
            break;
        case CellOverlay::Action::Close:
            m_player->close(id);
            break;
    }
}

void MainView::drawConfigSection() {
    sectionHeader("Configurações");
    bool changed = false;

    ImGui::TextUnformatted("Layout padrão do player");
    int lay = m_settings.layout;
    if (ImGui::RadioButton("Grade", &lay, 0)) changed = true;
    ImGui::SameLine();
    if (ImGui::RadioButton("Abas", &lay, 1)) changed = true;
    if (changed) {
        m_settings.layout = lay;
        m_player->setLayout(lay == 1 ? player::MultiPlayer::Layout::Tabs : player::MultiPlayer::Layout::Grid);
    }
    ImGui::Spacing();

    if (ImGui::SliderInt("Miniaturas simultâneas", &m_settings.maxThumbs, 1, 32)) {
        Thumbnails::get().setMaxConcurrent(m_settings.maxThumbs);
        changed = true;
    }
    ImGui::Spacing();

    if (ghostButton("Limpar cache de miniaturas", 240.0f)) Thumbnails::get().clearCache();
    ImGui::Spacing();

    char ua[256];
    std::snprintf(ua, sizeof(ua), "%s", m_settings.userAgent.c_str());
    ImGui::TextUnformatted("User-agent padrão");
    if (inputText("##ua", ua, sizeof(ua), "Mozilla/5.0 ...", 520.0f)) {
        m_settings.userAgent = ua;
        changed = true;
    }
    hint("Usado nos canais sem user-agent próprio (#EXTVLCOPT).");

    if (changed) saveSettings();
}

void MainView::loadSettings() {
    std::ifstream in(util::widen(settingsPath()));
    if (in) {
        try {
            const nlohmann::json j = nlohmann::json::parse(in);
            m_settings.layout = j.value("layout", 0);
            m_settings.maxThumbs = j.value("maxThumbs", 12);
            m_settings.userAgent = j.value("userAgent", std::string());
        } catch (...) {
            // Config corrompida: usa os padrões.
        }
    }
    m_player->setLayout(m_settings.layout == 1 ? player::MultiPlayer::Layout::Tabs
                                               : player::MultiPlayer::Layout::Grid);
    Thumbnails::get().setMaxConcurrent(m_settings.maxThumbs);
}

void MainView::saveSettings() const {
    nlohmann::json j{{"layout", m_settings.layout},
                     {"maxThumbs", m_settings.maxThumbs},
                     {"userAgent", m_settings.userAgent}};
    std::ofstream out(util::widen(settingsPath()));
    if (out) out << j.dump(2);
}

} // namespace dfiptv::ui

namespace dfiptv::ui {

// Tela cheia de uma célula: janela sem bordas no monitor atual, só esse vídeo
// (layout Abas com a célula selecionada). Guarda layout e seção para restaurar.
void MainView::enterFullscreen(const std::string& id) {
    if (!m_fsId.empty() || !m_player->isOpen(id)) return;
    m_fsPrevLayout = m_player->layout();
    m_fsPrevSection = m_section;
    m_fsId = id;
    m_player->select(id);
    m_player->setLayout(player::MultiPlayer::Layout::Tabs);
    m_section = Section::Player;
    m_app.setWindowFullscreen(true);
}

void MainView::exitFullscreen() {
    if (m_fsId.empty()) return;
    m_app.setWindowFullscreen(false);
    m_player->setLayout(m_fsPrevLayout);
    m_section = m_fsPrevSection;
    m_fsId.clear();
}

} // namespace dfiptv::ui
