#include "ui/PlaylistPanel.h"
#include "ui/Theme.h"
#include "app/App.h"
#include "core/Http.h"
#include "core/Util.h"
#include "parser/M3uParser.h"

#include <imgui.h>

#include <windows.h>
#include <commdlg.h>
#pragma comment(lib, "comdlg32.lib")

#include <cstdio>
#include <filesystem>

namespace dfiptv::ui {

namespace {

bool pickFile(HWND owner, std::string& out) {
    wchar_t buf[MAX_PATH * 4] = {};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = owner;
    ofn.lpstrFilter = L"Playlists M3U\0*.m3u;*.m3u8\0Todos os arquivos\0*.*\0";
    ofn.lpstrFile = buf;
    ofn.nMaxFile = static_cast<DWORD>(sizeof(buf) / sizeof(buf[0]));
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&ofn)) return false;
    out = util::narrow(buf);
    return true;
}

std::string deriveName(const std::string& src, bool isUrl) {
    if (isUrl) {
        const http::Url u = http::parseUrl(src);
        return (u.valid && !u.host.empty()) ? u.host : src;
    }
    const std::filesystem::path p(util::widen(src));
    return util::narrow(p.stem().wstring());
}

bool isHttpUrl(const std::string& s) {
    const std::string l = util::lower(s);
    return util::startsWith(l, "http://") || util::startsWith(l, "https://");
}

} // namespace

// Recarrega os canais de uma playlist em segundo plano; o resultado volta
// para a thread de UI via App::post.
void reloadPlaylist(ViewContext& ctx, const std::string& id) {
    models::Playlist* pl = ctx.state.playlists.find(id);
    if (!pl) return;
    ctx.state.loading.insert(id);
    ctx.state.errors.erase(id);
    const std::string source = pl->source;
    AppState* st = &ctx.state;
    App* app = &ctx.app;
    ctx.app.runAsync([app, st, id, source]() {
        parser::ParseResult res = parser::loadPlaylist(source, id);
        app->post([st, id, res = std::move(res)]() mutable {
            st->loading.erase(id);
            models::Playlist* target = st->playlists.find(id);
            if (!target) return;                      // removida enquanto carregava
            if (!res.ok) { st->errors[id] = res.error; return; }
            st->playlists.saveChannels(id, res.channels);
            st->bumpChannels();
        });
    });
}

std::string PlaylistPanel::draw() {
    m_openRequest.clear();
    sectionHeader("Playlists");
    if (primaryButton(m_adding ? "Fechar" : "+ Adicionar playlist", -1.0f)) {
        m_adding = !m_adding;
        m_formError.clear();
    }
    if (m_adding) drawForm();

    ImGui::Spacing();
    for (const auto& pl : m_ctx.state.playlists.all()) {
        drawItem(pl);
        ImGui::Separator();
    }
    if (m_ctx.state.playlists.all().empty()) hint("Nenhuma playlist salva.");

    if (m_openRemove) {
        ImGui::OpenPopup("Remover playlist?");
        m_openRemove = false;
    }
    drawRemoveModal();
    return m_openRequest;
}

void PlaylistPanel::drawForm() {
    ImGui::PushID("form");
    inputText("##src", m_source, sizeof(m_source), "URL (http/https) ou caminho do arquivo", -1.0f);
    if (ghostButton("Procurar arquivo...", -1.0f)) {
        std::string path;
        if (pickFile(static_cast<HWND>(m_ctx.app.nativeWindowHandle()), path))
            std::snprintf(m_source, sizeof(m_source), "%s", path.c_str());
    }
    inputText("##nome", m_name, sizeof(m_name), "Nome (opcional)", -1.0f);
    ImGui::TextUnformatted("Tipo:");
    ImGui::SameLine();
    ImGui::RadioButton("TV", &m_formType, 0);
    ImGui::SameLine();
    ImGui::RadioButton("Rádio", &m_formType, 1);
    if (primaryButton("Adicionar", 120.0f)) addPlaylist();
    if (!m_formError.empty())
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(col::kError), "%s", m_formError.c_str());
    ImGui::PopID();
}

// Caminho único de "adicionar playlist" (diálogo e --add-playlist): valida,
// salva os metadados e dispara o parse em segundo plano. Retorna o id, ou ""
// em erro (mensagem em m_formError).
std::string PlaylistPanel::addFromSource(const std::string& srcRaw, const std::string& nameRaw,
                                         models::ChannelType type) {
    const std::string src = util::trim(srcRaw);
    if (src.empty()) { m_formError = "Informe uma URL ou um arquivo."; return std::string(); }
    const bool isUrl = isHttpUrl(src);
    if (!isUrl && !util::fileExists(src)) { m_formError = "Arquivo não encontrado."; return std::string(); }

    models::Playlist pl;
    pl.id = util::randomHex(8);
    pl.source = src;
    pl.isUrl = isUrl;
    pl.addedAt = util::unixNow();
    pl.type = type;
    const std::string name = util::trim(nameRaw);
    pl.name = name.empty() ? deriveName(src, isUrl) : name;

    const std::string id = m_ctx.state.playlists.add(pl);
    m_ctx.state.playlists.save();
    if (m_ctx.state.activePlaylistId.empty()) m_ctx.state.activePlaylistId = id;
    m_ctx.state.bumpChannels();          // índice id -> canal coerente com a lista
    reloadPlaylist(m_ctx, id);
    m_formError.clear();
    return id;
}

void PlaylistPanel::addPlaylist() {
    const std::string id = addFromSource(m_source, m_name,
                                         m_formType == 1 ? models::ChannelType::Radio : models::ChannelType::Tv);
    if (id.empty()) return;
    m_source[0] = '\0';
    m_name[0] = '\0';
    m_adding = false;
}

void PlaylistPanel::drawItem(const models::Playlist& pl) {
    ImGui::PushID(pl.id.c_str());
    const bool active  = m_ctx.state.activePlaylistId == pl.id;
    const bool loading = m_ctx.state.loading.count(pl.id) > 0;

    if (m_renamingId == pl.id) {
        const bool enter = inputText("##ren", m_renameBuf, sizeof(m_renameBuf), "Novo nome", -1.0f,
                                     ImGuiInputTextFlags_EnterReturnsTrue);
        if (primaryButton("Salvar", 90.0f) || enter) {
            const std::string novo = util::trim(m_renameBuf);
            if (!novo.empty()) {
                m_ctx.state.playlists.rename(pl.id, novo);
            }
            m_renamingId.clear();
        }
        ImGui::SameLine();
        if (ghostButton("Cancelar", 90.0f)) m_renamingId.clear();
        ImGui::PopID();
        return;
    }

    textEllipsis(pl.name.c_str(), ImGui::GetContentRegionAvail().x, active ? col::kAccentHover : col::kText);
    if (primaryButton("Abrir", 90.0f)) m_openRequest = pl.id;
    ImGui::SameLine();

    if (loading) {
        hint("carregando...");
    } else {
        const std::string info = std::string(pl.type == models::ChannelType::Radio ? "Rádio" : "TV") + " · " +
                                 std::to_string(pl.channels.size()) + " canais" + (pl.isUrl ? " · URL" : "");
        hint(info.c_str());
    }
    auto err = m_ctx.state.errors.find(pl.id);
    if (err != m_ctx.state.errors.end())
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(col::kError), "%s", err->second.c_str());

    ImGui::BeginDisabled(loading);
    if (ghostButton("Recarregar")) reloadPlaylist(m_ctx, pl.id);
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ghostButton("Renomear")) {
        m_renamingId = pl.id;
        std::snprintf(m_renameBuf, sizeof(m_renameBuf), "%s", pl.name.c_str());
    }
    ImGui::SameLine();
    if (dangerButton("Remover")) {
        m_removeId = pl.id;
        m_openRemove = true;
    }
    ImGui::PopID();
}

void PlaylistPanel::drawRemoveModal() {
    if (!ImGui::BeginPopupModal("Remover playlist?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
    std::string name = "?";
    for (const auto& pl : m_ctx.state.playlists.all())
        if (pl.id == m_removeId) name = pl.name;
    ImGui::Text("Remover a playlist \"%s\"?", name.c_str());
    hint("Os canais deixam de aparecer. Favoritos são mantidos.");
    if (dangerButton("Remover", 120.0f)) {
        removePlaylist(m_removeId);
        m_removeId.clear();
        ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ghostButton("Cancelar", 120.0f)) {
        m_removeId.clear();
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

void PlaylistPanel::removePlaylist(const std::string& id) {
    AppState& st = m_ctx.state;
    if (const models::Playlist* pl = st.playlists.find(id)) {
        for (const auto& ch : pl->channels)
            if (m_ctx.player.isOpen(ch.id)) m_ctx.player.close(ch.id);
    }
    st.playlists.remove(id);
    st.playlists.save();
    st.errors.erase(id);
    st.loading.erase(id);
    if (st.activePlaylistId == id) {
        const auto& all = st.playlists.all();
        st.activePlaylistId = all.empty() ? std::string() : all.front().id;
    }
    st.bumpChannels();
}

} // namespace dfiptv::ui
