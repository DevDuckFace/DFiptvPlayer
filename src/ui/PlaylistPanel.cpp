#include "ui/PlaylistPanel.h"
#include "ui/Fonts.h"
#include "ui/Theme.h"
#include "app/App.h"
#include "core/Http.h"
#include "core/Util.h"

#include <imgui.h>

#include <windows.h>
#include <commdlg.h>
#pragma comment(lib, "comdlg32.lib")

#include <sys/stat.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>

namespace dfiptv::ui {

namespace {

bool pickFile(HWND owner, std::string& out) {
    wchar_t buf[MAX_PATH * 4] = {};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = owner;
    std::wstring filter = util::widen(tr("add.filter_m3u"));
    filter.append(L"\0*.m3u;*.m3u8\0", 15).append(util::widen(tr("add.filter_all"))).append(L"\0*.*\0", 5);
    ofn.lpstrFilter = filter.c_str();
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

std::string loadError(const parser::ParseResult& r) {
    if (r.errorKey.empty()) return msg("playlist.error.no_channels");
    return r.errorArg.empty() ? msg(r.errorKey.c_str()) : msg(r.errorKey.c_str(), r.errorArg);
}

// Recarrega os canais de uma playlist em segundo plano; o resultado volta
// para a thread de UI via App::post.
void reloadPlaylist(ViewContext& ctx, const std::string& id) {
    models::Playlist* pl = ctx.state.playlists.find(id);
    if (!pl || ctx.state.loading.count(id)) return;
    ctx.state.loading.insert(id);
    ctx.state.errors.erase(id);
    ctx.app.runAsync([app = &ctx.app, st = &ctx.state, id, source = pl->source]() {
        parser::ParseResult res = parser::loadPlaylist(source, id);
        app->post([st, id, res = std::move(res)]() {
            st->loading.erase(id);
            if (!st->playlists.find(id)) return;      // removida enquanto carregava
            if (!res.ok) { st->errors[id] = loadError(res); return; }
            st->playlists.saveChannels(id, res.channels);
            st->bumpChannels();
        });
    });
}

// ---------------------------------------------------------------------------
// Textos e dados em cache
// ---------------------------------------------------------------------------
std::string formatAgo(int64_t t) {
    const int64_t d = util::unixNow() - t;
    if (d < 60) return tr("ago.now");
    if (d < 3600) return trf("ago.minutes", d / 60);
    if (d < 86400) return trf("ago.hours", d / 3600);
    return trf("ago.days", d / 86400);
}

const AppState::Info& AppState::info(const std::string& id) {
    if (auto it = m_info.find(id); it != m_info.end()) return it->second;
    Info i;
    i.hidden = playlists.hiddenCount(id);
    i.checkedAt = playlists.lastChecked(id);
    struct _stat64 st{};
    if (_wstat64(util::widen(playlists.dir() + "\\cache\\" + id + ".json").c_str(), &st) == 0) i.updatedAt = st.st_mtime;
    return m_info[id] = i;
}

void openChannel(ViewContext& ctx, const models::Channel& channel) {
    const bool wasEmpty = ctx.player.count() == 0;
    models::Channel ch = channel;
    if (ch.userAgent.empty()) ch.userAgent = ctx.state.defaultUserAgent;
    ctx.player.open(ch);
    if (wasEmpty) ctx.goPlayer = true;
}

// ---------------------------------------------------------------------------
// Checar playlist
// ---------------------------------------------------------------------------
void startCheck(ViewContext& ctx, const std::string& id) {
    CheckJob& job = ctx.state.check;
    const models::Playlist* pl = ctx.state.playlists.find(id);
    if (job.active || !pl) return;
    // A lista completa: um canal escondido que voltou ao ar reaparece.
    std::vector<models::Channel> all = ctx.state.playlists.allChannels(id);
    if (all.empty()) return;
    job.playlistId = id;
    job.message.clear();
    job.canUndo = job.asking = false;
    job.startedAt = ImGui::GetTime();
    job.active = true;
    job.checker.start(std::move(all));
}

namespace {

// Grava o resultado: fora do ar sai (se `hide`), no ar volta, sem certeza fica como estava.
void applyCheck(ViewContext& ctx, bool hide) {
    CheckJob& job = ctx.state.check;
    AppState& st = ctx.state;
    job.asking = false;
    job.before = st.playlists.hiddenIds(job.playlistId);
    std::unordered_set<std::string> hidden = job.before;
    std::size_t removed = 0, returned = 0;
    if (hide) for (const auto& id : job.offline) removed += hidden.insert(id).second;
    for (const auto& id : job.online) returned += hidden.erase(id);

    if (removed + returned == 0) {
        job.message = !hide ? msg("check.none_removed")
                    : job.offline.empty() ? msg("check.all_good")
                    : msg("check.no_change");
    } else if (st.playlists.setHidden(job.playlistId, hidden)) {
        job.canUndo = true;
        job.message = msg("check.done", removed, returned);
    } else {
        job.message = msg("check.save_failed");
    }
    st.playlists.setLastChecked(job.playlistId, util::unixNow());
    st.bumpChannels();
}

} // namespace

void pollCheck(ViewContext& ctx) {
    CheckJob& job = ctx.state.check;
    if (!job.active) return;
    const checker::Progress p = job.checker.progress();
    if (p.running || (!p.finished && !p.cancelled)) return;
    job.active = false;

    AppState& st = ctx.state;
    if (!st.playlists.find(job.playlistId)) return;
    if (!p.abortReason.empty()) {
        job.message = msg(p.abortKey.c_str());
        return;
    }
    if (p.cancelled) {
        job.message = msg("check.cancelled");
        return;
    }
    job.offline.clear();
    job.online.clear();
    const auto results = job.checker.results();
    for (const auto& [id, r] : results) {
        if (r.health == checker::Health::Offline) job.offline.push_back(id);
        else if (r.health == checker::Health::Online) job.online.push_back(id);
    }
    // Quase tudo fora do ar costuma ser a rede de casa, não os canais: pergunta antes.
    if (job.offline.size() * 100 > results.size() * 60) {
        job.asking = true;
        job.message = msg("check.most_offline", job.offline.size(), results.size());
        return;
    }
    applyCheck(ctx, true);
}

namespace {

// Volta exatamente ao conjunto de antes da checagem.
void undoCheck(ViewContext& ctx) {
    CheckJob& job = ctx.state.check;
    ctx.state.playlists.setHidden(job.playlistId, job.before);
    job.message.clear();
    job.canUndo = false;
    ctx.state.bumpChannels();
}

std::string remaining(const checker::Progress& p, double elapsed) {
    if (p.done < 20 || elapsed < 5.0) return tr("check.time_unknown");
    const double left = elapsed / p.done * (p.total - p.done);
    if (left < 60) return tr("check.time_short");
    return trf("check.time_left", static_cast<int>(left / 60 + 0.5));
}

} // namespace

void drawCheckStrip(ViewContext& ctx, const std::string& playlistId) {
    CheckJob& job = ctx.state.check;
    if (job.playlistId != playlistId || (!job.active && job.message.empty())) return;
    beginPanel("##checagem", ImVec2(0, 0), S(10), true);
    const float right = ImGui::GetContentRegionAvail().x;
    const ImVec2 p0 = ImGui::GetCursorPos();
    if (job.active) {
        // Duas linhas e uma barra fina: numa tela pequena os cards precisam do espaço.
        const checker::Progress p = job.checker.progress();
        const float bw = buttonWidth(tr("common.cancel")), textW = right - bw - S(16);
        const ImVec2 o = ImGui::GetCursorScreenPos();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        ImFont *mf = fonts().medium, *sf = fonts().small_;
        const std::string head = trf("check.progress", p.done, p.total);
        const std::string sub = trf("check.online", p.online) + "  ·  " + trf("check.offline", p.offline) +
                                (p.unknown ? "  ·  " + trf("check.unknown", p.unknown) : "") +
                                "  ·  " + remaining(p, ImGui::GetTime() - job.startedAt);
        const float headW = mf->CalcTextSizeA(mf->FontSize, FLT_MAX, 0, head.c_str()).x;
        drawTextFit(dl, mf, o, textW, col::kText, head.c_str());
        drawTextFit(dl, sf, ImVec2(o.x + headW + S(14), o.y + S(1)), textW - headW - S(14), col::kTextDim, sub.c_str());
        drawTextFit(dl, sf, ImVec2(o.x, o.y + S(20)), textW, col::kTextDim,
                    tr("check.antivirus"));
        ImGui::SetCursorPos(ImVec2(p0.x + right - bw, p0.y + S(3)));
        if (button(tr("common.cancel"), ButtonStyle::Secondary, bw, S(30))) job.checker.cancel();
        ImGui::SetCursorPos(ImVec2(p0.x, p0.y + S(42)));
        progressBar(p.total ? static_cast<float>(p.done) / static_cast<float>(p.total) : 0.0f, 0, S(4));
    } else {
        // Da direita para a esquerda: dispensar, depois os botões; o texto fica com o resto.
        float x = p0.x + right;
        auto place = [&](float w) { x -= w; ImGui::SetCursorPos(ImVec2(x, p0.y)); };
        bool dismiss = false, keep = false, take = false, undo = false;
        if (job.asking) {
            const float kw = buttonWidth(tr("check.keep")), tw = buttonWidth(tr("check.take_out"));
            place(kw);
            keep = button(tr("check.keep"), ButtonStyle::Primary, kw, S(30));
            place(tw + S(8));
            take = button(tr("check.take_out"), ButtonStyle::Secondary, tw, S(30));
        } else {
            place(S(28));
            dismiss = iconButton("fechar", Icon::Close, S(28), S(28), tr("common.dismiss"));
            if (job.canUndo) {
                const float bw = buttonWidth(tr("common.undo"));
                place(bw + S(8));
                undo = button(tr("common.undo"), ButtonStyle::Secondary, bw, S(30));
            }
        }
        const float textW = x - p0.x - S(12);
        const std::string text = i18n::text(job.message);
        const float textH = ImGui::CalcTextSize(text.c_str(), nullptr, false, textW).y;
        ImGui::SetCursorPos(ImVec2(p0.x, p0.y + std::max(0.0f, (S(30) - textH) * 0.5f)));
        ImGui::PushTextWrapPos(p0.x + textW);
        ImGui::TextUnformatted(text.c_str());
        ImGui::PopTextWrapPos();
        if (keep) applyCheck(ctx, false);
        else if (take) applyCheck(ctx, true);
        else if (undo) undoCheck(ctx);
        else if (dismiss) job.message.clear();
    }
    endPanel();
    ImGui::Dummy(ImVec2(0, S(4)));
}

// ---------------------------------------------------------------------------
// Tela
// ---------------------------------------------------------------------------
std::string PlaylistPanel::draw() {
    m_openRequest.clear();
    m_openRequest.swap(m_addedOpen);
    const auto& all = m_ctx.state.playlists.all();
    if (all.empty()) {
        if (emptyState(Icon::List, tr("playlists.first"), tr("playlists.first_text"),
                       tr("common.add_playlist"), Icon::Plus))
            requestAdd();
    } else {
        const float addW = buttonWidth(tr("common.add_playlist"), true);
        const float right = ImGui::GetContentRegionAvail().x;
        const ImVec2 at = ImGui::GetCursorPos();
        ImGui::SetCursorPosY(at.y + S(3));
        title(tr("nav.playlists"));
        ImGui::SetCursorPos(ImVec2(at.x + right - addW, at.y));
        if (button(tr("common.add_playlist"), ButtonStyle::Primary, addW, 0, Icon::Plus)) requestAdd();
        ImGui::SetCursorPos(ImVec2(at.x, at.y + S(50)));

        ImGui::BeginChild("##lista", ImGui::GetContentRegionAvail());
        const float gap = S(12), avail = ImGui::GetContentRegionAvail().x;
        const int cols = std::max(1, static_cast<int>((avail + gap) / (S(320) + gap)));
        const float w = std::floor((avail - gap * (cols - 1)) / cols);
        // Um erro longo aumenta os cards, para o texto aparecer inteiro.
        float h = S(172);
        for (const auto& pl : all)
            if (auto e = m_ctx.state.errors.find(pl.id); e != m_ctx.state.errors.end())
                h = std::max(h, S(156) + fonts().small_->CalcTextSizeA(fonts().small_->FontSize, FLT_MAX, w - S(32), i18n::text(e->second).c_str()).y);
        for (std::size_t i = 0; i < all.size(); ++i) {
            if (i % static_cast<std::size_t>(cols)) ImGui::SameLine(0, gap);
            else if (i) ImGui::Dummy(ImVec2(0, gap - ImGui::GetStyle().ItemSpacing.y * 2));
            drawCard(all[i], w, h);
        }
        ImGui::EndChild();
    }

    if (m_wantAdd)    { ImGui::OpenPopup("adicionar"); m_wantAdd = false; }
    if (m_wantRename) { ImGui::OpenPopup("renomear"); m_wantRename = false; }
    if (m_wantRemove) { ImGui::OpenPopup("remover"); m_wantRemove = false; }
    drawAddDialog();
    drawRenameDialog();
    drawRemoveDialog();
    return m_openRequest;
}

void PlaylistPanel::drawCard(const models::Playlist& pl, float w, float h) {
    AppState& st = m_ctx.state;
    const AppState::Info info = st.info(pl.id);
    const bool loading = st.loading.count(pl.id) > 0;
    const bool checking = st.check.active && st.check.playlistId == pl.id;
    const bool radio = pl.type == models::ChannelType::Radio;

    ImGui::PushID(pl.id.c_str());
    beginPanel("##card", ImVec2(w, h), S(16));
    const float inner = ImGui::GetContentRegionAvail().x;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();

    // Ícone do tipo, nome e quantidade.
    dl->AddRectFilled(p, ImVec2(p.x + S(40), p.y + S(40)), col::kThumb, S(6));
    drawIcon(dl, radio ? Icon::Radio : Icon::Watching, ImVec2(p.x + S(20), p.y + S(20)), S(20), col::kText);
    const float tx = p.x + S(52), tw = inner - S(52);
    drawTextFit(dl, fonts().medium, ImVec2(tx, p.y), tw, col::kText, pl.name.c_str());
    const std::string kind = std::string(tr(radio ? "type.radio" : "type.tv")) + "  ·  " + trf("count.channels", pl.channels.size());
    drawTextFit(dl, fonts().small_, ImVec2(tx, p.y + S(22)), tw, col::kTextDim, kind.c_str());

    // Situação: erro, carregando, checando ou as datas.
    const float y1 = p.y + S(52), y2 = p.y + S(74);
    if (auto err = st.errors.find(pl.id); err != st.errors.end()) {
        drawTextFit(dl, fonts().small_, ImVec2(p.x, y1), inner, col::kError, tr("playlists.update_failed"));
        ImGui::SetCursorScreenPos(ImVec2(p.x, y2));
        ImGui::PushFont(fonts().small_);
        textWrapped(i18n::text(err->second).c_str(), col::kTextDim, inner);
        ImGui::PopFont();
    } else {
        std::string line = loading ? tr("playlists.updating")
                         : info.updatedAt ? trf("playlists.updated", formatAgo(info.updatedAt)) : tr("playlists.never_updated");
        drawTextFit(dl, fonts().small_, ImVec2(p.x, y1), inner, col::kTextDim, line.c_str());
        if (checking) {
            const checker::Progress c = st.check.checker.progress();
            line = trf("playlists.checking", c.total ? c.done * 100 / c.total : 0);
        } else {
            line = info.checkedAt ? trf("playlists.checked", formatAgo(info.checkedAt)) : tr("playlists.never_checked");
            if (info.hidden) line += "  ·  " + trf("count.hidden", info.hidden);
        }
        drawTextFit(dl, fonts().small_, ImVec2(p.x, y2), inner, checking ? col::kAccentHover : col::kTextDim, line.c_str());
    }

    ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + h - S(32) - S(34)));
    if (button(tr("common.open"), ButtonStyle::Primary, inner - S(42), S(34))) m_openRequest = pl.id;
    ImGui::SameLine(0, S(8));
    if (iconButton("mais", Icon::More, S(34), S(34), tr("playlists.more"))) ImGui::OpenPopup("acoes");
    if (ImGui::BeginPopup("acoes")) {
        if (ImGui::MenuItem(tr("playlists.menu_check"), nullptr, false, !st.check.active && !loading && (info.hidden || !pl.channels.empty())))
            startCheck(m_ctx, pl.id);
        if (ImGui::MenuItem(tr("playlists.menu_update"), nullptr, false, !loading && !checking)) reloadPlaylist(m_ctx, pl.id);
        if (info.hidden && ImGui::MenuItem(tr("playlists.menu_restore"), nullptr, false, !checking)) {
            st.playlists.restoreHidden(pl.id);
            if (st.check.playlistId == pl.id && !st.check.active) { st.check.message.clear(); st.check.asking = false; }
            st.bumpChannels();
        }
        if (ImGui::MenuItem(tr("playlists.menu_rename"))) {
            m_targetId = pl.id;
            std::snprintf(m_renameBuf, sizeof(m_renameBuf), "%s", pl.name.c_str());
            m_wantRename = true;
        }
        ImGui::Separator();
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(col::kError));
        if (ImGui::MenuItem(tr("common.remove"))) { m_targetId = pl.id; m_wantRemove = true; }
        ImGui::PopStyleColor();
        ImGui::EndPopup();
    }
    endPanel();
    ImGui::PopID();
}

void PlaylistPanel::drawAddDialog() {
    if (!beginDialog("adicionar", S(500))) return;
    title(tr("common.add_playlist"));
    ImGui::Dummy(ImVec2(0, S(4)));

    hint(tr("add.source"));
    const float browse = buttonWidth(tr("add.browse"));
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    bool submit = inputText("##src", m_source, sizeof(m_source), tr("add.source_example"),
                            ImGui::GetContentRegionAvail().x - browse - S(8), ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine();
    if (button(tr("add.browse"), ButtonStyle::Secondary, browse, ImGui::GetFrameHeight())) {
        std::string path;
        if (pickFile(static_cast<HWND>(m_ctx.app.nativeWindowHandle()), path))
            std::snprintf(m_source, sizeof(m_source), "%s", path.c_str());
    }
    hint(tr("add.name"));
    submit |= inputText("##nome", m_name, sizeof(m_name), tr("add.name_hint"), -1.0f, ImGuiInputTextFlags_EnterReturnsTrue);
    hint(tr("add.type"));
    const char* types[] = {tr("type.tv"), tr("type.radio")};
    segmented("tipo", types, 2, &m_formType);
    if (!m_formError.empty()) {
        textWrapped(i18n::text(m_formError).c_str(), col::kError);
    }

    ImGui::Dummy(ImVec2(0, S(8)));
    if (m_adding) {
        const ImVec2 at = ImGui::GetCursorPos();
        ImGui::SetCursorPosY(at.y + S(9));
        spinner(S(8), S(2));
        ImGui::SetCursorPos(ImVec2(at.x + S(26), at.y + (S(34) - ImGui::GetFontSize()) * 0.5f - S(1)));
        ImGui::TextUnformatted(tr("add.downloading"));
        ImGui::SetCursorPos(at);
    }
    const float ok = buttonWidth(tr("common.add")), no = buttonWidth(tr("common.cancel"));
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - ok - no - S(8));
    if (button(tr("common.cancel"), ButtonStyle::Secondary, no) || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
        ++m_addToken;          // o resultado do download em andamento é ignorado
        m_adding = false;
        ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine(0, S(8));
    ImGui::BeginDisabled(m_adding);
    if ((button(tr("common.add"), ButtonStyle::Primary, ok) || submit) && !m_adding)
        startAdd(m_source, m_name, m_formType == 1 ? models::ChannelType::Radio : models::ChannelType::Tv, false);
    ImGui::EndDisabled();
    if (m_closeAdd) {
        m_closeAdd = false;
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

void PlaylistPanel::drawRenameDialog() {
    if (!beginDialog("renomear", S(420))) return;
    title(tr("rename.title"));
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    const bool enter = inputText("##novo", m_renameBuf, sizeof(m_renameBuf), tr("rename.hint"), -1.0f, ImGuiInputTextFlags_EnterReturnsTrue);
    const std::string novo = util::trim(m_renameBuf);
    ImGui::Dummy(ImVec2(0, S(8)));
    const float ok = buttonWidth(tr("common.ok_save")), no = buttonWidth(tr("common.cancel"));
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - ok - no - S(8));
    if (button(tr("common.cancel"), ButtonStyle::Secondary, no) || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
    ImGui::SameLine(0, S(8));
    ImGui::BeginDisabled(novo.empty());
    if (button(tr("common.ok_save"), ButtonStyle::Primary, ok) || (enter && !novo.empty())) {
        m_ctx.state.playlists.rename(m_targetId, novo);
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndDisabled();
    ImGui::EndPopup();
}

void PlaylistPanel::drawRemoveDialog() {
    if (!beginDialog("remover", S(420))) return;
    const models::Playlist* pl = m_ctx.state.playlists.find(m_targetId);
    title(tr("remove.title"));
    textWrapped(trf("remove.text", pl ? pl->name : std::string()).c_str());
    ImGui::Dummy(ImVec2(0, S(8)));
    const float ok = buttonWidth(tr("common.remove")), no = buttonWidth(tr("common.cancel"));
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - ok - no - S(8));
    if (button(tr("common.cancel"), ButtonStyle::Secondary, no) || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
    ImGui::SameLine(0, S(8));
    if (button(tr("common.remove"), ButtonStyle::Danger, ok)) {
        removePlaylist(m_targetId);
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

// Caminho único de "adicionar playlist" (diálogo e --add-playlist): baixa a lista
// em segundo plano e só cria a playlist se vier algum canal. Um erro fica no diálogo.
void PlaylistPanel::startAdd(const std::string& srcRaw, const std::string& nameRaw, models::ChannelType type, bool open) {
    models::Playlist pl;
    pl.source = util::trim(srcRaw);
    pl.isUrl = isHttpUrl(pl.source);
    m_formError.clear();
    if (pl.source.empty()) m_formError = msg("add.no_source");
    else if (!pl.isUrl && !util::fileExists(pl.source)) m_formError = msg("add.no_file");
    if (!m_formError.empty()) { m_wantAdd = open; return; }

    pl.id = util::randomHex(8);
    pl.type = type;
    pl.name = util::trim(nameRaw);
    if (pl.name.empty()) pl.name = deriveName(pl.source, pl.isUrl);
    m_adding = true;
    m_ctx.app.runAsync([this, app = &m_ctx.app, token = ++m_addToken, pl = std::move(pl), open]() mutable {
        parser::ParseResult res = parser::loadPlaylist(pl.source, pl.id);
        app->post([this, token, pl = std::move(pl), res = std::move(res), open]() mutable {
            if (token != m_addToken) return;     // cancelado
            m_adding = false;
            if (!res.ok || res.channels.empty()) {
                m_formError = loadError(res);
                m_wantAdd = open;                // sem diálogo aberto (--add-playlist): abre para mostrar o erro
                return;
            }
            AppState& st = m_ctx.state;
            const std::string id = pl.id;
            pl.addedAt = util::unixNow();
            pl.channels = std::move(res.channels);
            st.playlists.add(std::move(pl));     // grava os metadados e o cache
            if (st.activePlaylistId.empty() || open) st.activePlaylistId = id;
            st.bumpChannels();
            if (open) { m_addedOpen = id; return; }
            m_source[0] = m_name[0] = '\0';
            m_closeAdd = true;
        });
    });
}

void PlaylistPanel::removePlaylist(const std::string& id) {
    AppState& st = m_ctx.state;
    if (st.check.playlistId == id) {
        st.check.checker.cancel();
        st.check.message.clear();
        st.check.asking = false;
    }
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
