#include "ui/SubtitleSpeech.h"
#include "core/I18n.h"
#include "ui/AppState.h"
#include "ui/Fonts.h"
#include "ui/Theme.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace dfiptv::ui {

using subtitles::ModelKind;
using subtitles::SubtitleService;
using subtitles::TinyPack;
using subtitles::TinyStatus;

namespace {

constexpr const char* kAuto = "auto";

bool speaks(const TinyPack& p, const std::string& language) {
    return std::any_of(p.languages.begin(), p.languages.end(), [&](const std::string& l) { return l == language || l.starts_with(language + "-"); });
}

// O detector pode dizer só "zh", e o pacote ter "zh-Hans".
const TinyPack* packOf(const TinyStatus& t, const std::string& language) {
    for (const TinyPack& p : t.packs) if (speaks(p, language)) return &p;
    return nullptr;
}

uint64_t toDownload(const TinyStatus& t, const std::string& language) {
    const TinyPack* p = language == kAuto ? nullptr : packOf(t, language);
    return t.baseBytes + (p && !p->installed ? p->bytes : 0);
}

bool ready(const TinyStatus& t, const std::string& language) {
    if (t.baseBytes) return false;
    const TinyPack* p = packOf(t, language);
    return language == kAuto || (p && p->installed);
}

// Variantes ("ar-EG") ficam de fora quando o próprio idioma ("ar") também está no pacote.
std::string names(const std::vector<std::string>& languages, const std::string& except = {}) {
    std::string out;
    for (const auto& l : languages) {
        if (l == except) continue;
        if (const auto cut = l.find_first_of("-_"); cut != std::string::npos && std::find(languages.begin(), languages.end(), l.substr(0, cut)) != languages.end()) continue;
        if (!out.empty()) out += tr("tiny.comma");
        out += i18n::languageName(l);
    }
    return out;
}

// Os nomes dos idiomas têm letras que o atlas do ImGui pode não ter: nada de hint() com eles.
void note(const std::string& text, ImU32 color = col::kTextDim) {
    ImGui::PushFont(fonts().small_);
    textWrapped(text.c_str(), color);
    ImGui::PopFont();
}

void place(const char* label) {
    ImGui::SameLine(0, S(8));
    if (ImGui::GetContentRegionAvail().x < buttonWidth(label)) ImGui::NewLine();
}

// Botão comprido: em janela estreita ou escala grande, não passa da borda.
bool wideButton(const std::string& label, ButtonStyle style = ButtonStyle::Secondary) {
    const float room = ImGui::GetContentRegionAvail().x;
    return button(label.c_str(), style, buttonWidth(label.c_str()) > room ? room : 0.0f);
}

// Pergunta antes de baixar tudo ou de apagar. Verdadeiro no sim.
bool confirm(const char* id, const char* heading, const std::string& text, const std::string& yes, ButtonStyle style) {
    bool answer = false;
    if (!beginDialog(id, std::min(S(460), ImGui::GetMainViewport()->Size.x - S(32)))) return false;
    title(heading);
    ImGui::Dummy(ImVec2(0, S(4)));
    textWrapped(text.c_str(), col::kTextDim);
    ImGui::Dummy(ImVec2(0, S(8)));
    if (button(yes.c_str(), style, 0.0f, S(36))) { answer = true; ImGui::CloseCurrentPopup(); }
    place(tr("common.cancel"));
    if (button(tr("common.cancel"), ButtonStyle::Secondary, 0.0f, S(36)) || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
    return answer;
}

} // namespace

std::string fileSize(uint64_t bytes) {
    if (bytes < 999'500'000) return trf("models.size", std::max<uint64_t>(1, (bytes + 500'000) / 1'000'000));
    const uint64_t tenths = (bytes + 50'000'000) / 100'000'000;
    const bool dot = i18n::language() == i18n::Lang::En || i18n::language() == i18n::Lang::Zh;
    return trf("tiny.gb", std::to_string(tenths / 10) + (dot ? "." : ",") + std::to_string(tenths % 10));
}

void SubtitleSpeech::tick(SubtitleService& service) {
    if (m_useAfter.empty() || service.busy()) return;
    const TinyStatus t = service.tiny();
    if (t.step != TinyStatus::Step::Failed && ready(t, m_useAfter)) service.useTiny(m_useAfter);
    m_useAfter.clear();
}

std::string SubtitleSpeech::notice(const TinyStatus& t) {
    if (!t.inUse || t.missing.empty()) return {};
    if (!packOf(t, t.missing)) return trf("tiny.unsupported", i18n::languageName(t.missing));
    if (t.step == TinyStatus::Step::Downloading || t.step == TinyStatus::Step::Testing) return tr("tiny.notice_busy");
    return trf("tiny.notice", i18n::languageName(t.missing), fileSize(toDownload(t, t.missing)));
}

bool SubtitleSpeech::draw(SubtitleService& service, bool busy) {
    using Step = TinyStatus::Step;
    const TinyStatus t = service.tiny();
    if (m_view == (t.inUse ? 1 : 0)) m_view = -1;
    if (m_language == t.language && t.inUse) m_language.clear();
    const std::string language = m_language.empty() ? t.language : m_language;

    ImGui::BeginDisabled(busy);
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * (busy ? 0.5f : 1.0f));
    const char* options[] = {tr("models.default"), "TinyASR"};
    int view = m_view < 0 ? (t.inUse ? 1 : 0) : m_view;
    if (segmented("quem-ouve", options, 2, &view)) {
        m_view = view;
        if (view == 0 && t.inUse) service.chooseModel(ModelKind::Speech, "");
        else if (view == 1 && ready(t, language)) service.useTiny(language);
    }
    ImGui::PopStyleVar();
    ImGui::EndDisabled();
    note(tr(view ? "tiny.hint" : "tiny.default_hint"));
    if (view == 0) return true;

    ImGui::Dummy(ImVec2(0, 0));
    ImGui::TextUnformatted(tr("tiny.spoken"));
    note(tr("tiny.spoken_hint"));
    ImGui::BeginDisabled(busy);
    drawPicker(service, t, language);
    ImGui::EndDisabled();

    if (t.step == Step::Downloading || t.step == Step::Testing) {
        drawProgress(service, t);
    } else {
        if (t.step == Step::Failed && !t.reasonKey.empty()) note(std::string(tr(t.reasonKey.c_str())) + " " + tr("models.kept"), col::kError);
        ImGui::BeginDisabled(busy);
        drawDownload(service, t, language);
        ImGui::EndDisabled();
    }
    note(tr("tiny.tested"));
    ImGui::Dummy(ImVec2(0, 0));
    drawAll(service, t, language, busy);
    return false;
}

// Lista com busca. Escolher um que falta não troca nada: só mostra o que há para baixar.
void SubtitleSpeech::drawPicker(SubtitleService& service, const TinyStatus& t, const std::string& language) {
    ImFont* f = fonts().regular;
    const auto label = [](const std::string& l) { return l == kAuto ? std::string(tr("tiny.auto")) : i18n::languageTitle(l); };
    const float h = S(34), row = S(32), width = std::min(S(360), ImGui::GetContentRegionAvail().x);
    const ImVec2 p = ImGui::GetCursorScreenPos(), b(p.x + width, p.y + h);
    ImGui::PushID("falado");
    if (ImGui::InvisibleButton("campo", ImVec2(width, h))) { m_search[0] = '\0'; ImGui::OpenPopup("idiomas"); }
    const bool hot = ImGui::IsItemHovered(), open = ImGui::IsPopupOpen("idiomas");
    if (hot) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, b, hot ? col::kCardHover : col::kField, S(6));
    dl->AddRect(p, b, open ? col::kAccent : col::kFieldBorder, S(6));
    drawTextFit(dl, f, ImVec2(p.x + S(12), p.y + (h - f->FontSize) * 0.5f - S(1)), width - S(44), col::kText, label(language).c_str());
    const ImVec2 c(b.x - S(18), p.y + h * 0.5f);
    const ImVec2 tip[3] = {{c.x - S(4), c.y - S(2)}, {c.x, c.y + S(2)}, {c.x + S(4), c.y - S(2)}};
    dl->AddPolyline(tip, 3, col::kTextDim, 0, std::max(1.0f, S(1.6f)));
    if (!open) { ImGui::PopID(); return; }

    // Embaixo do campo ou, sem espaço, em cima.
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const float above = p.y - vp->Pos.y, below = vp->Pos.y + vp->Size.y - b.y, frame = S(34 + 6 * 2 + 4 + 8);
    const bool up = below < S(300) && above > below;
    const float listH = std::clamp((up ? above : below) - frame - S(8), row * 2, row * 9);
    ImGui::SetNextWindowPos(ImVec2(p.x, up ? p.y - S(4) : b.y + S(4)), ImGuiCond_Always, ImVec2(0, up ? 1.0f : 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(S(6), S(6)));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, S(4)));
    if (ImGui::BeginPopup("idiomas")) {
        const float inner = width - S(12);
        searchInput("##busca-idioma", m_search, sizeof(m_search), tr("tiny.search"), inner, ImGui::IsWindowAppearing());
        std::vector<std::string> list;
        for (const TinyPack& pack : t.packs)
            for (const auto& l : pack.languages)
                if (std::find(list.begin(), list.end(), l) == list.end() && i18n::languageMatches(l, m_search)) list.push_back(l);
        i18n::sortByName(list);
        if (!m_search[0]) list.insert(list.begin(), kAuto);

        std::string picked;
        if (!list.empty() && m_search[0] && ImGui::IsKeyPressed(ImGuiKey_Enter, false)) picked = list.front();
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
        ImGui::BeginChild("##lista", ImVec2(inner, listH));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
        if (list.empty()) note(tr("tiny.no_match"));
        ImGuiListClipper clip;
        clip.Begin(static_cast<int>(list.size()), row);
        while (clip.Step()) {
            for (int i = clip.DisplayStart; i < clip.DisplayEnd; ++i) {
                const std::string& l = list[static_cast<std::size_t>(i)];
                const float w = ImGui::GetContentRegionAvail().x;
                const ImVec2 a = ImGui::GetCursorScreenPos(), e(a.x + w, a.y + row);
                if (ImGui::InvisibleButton(l.c_str(), ImVec2(w, row))) picked = l;
                const bool over = ImGui::IsItemHovered();
                if (over) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                ImDrawList* pl = ImGui::GetWindowDrawList();
                if (over || l == language) pl->AddRectFilled(a, ImVec2(e.x - S(4), e.y), over ? col::kCardHover : col::kSelected, S(6));
                float right = e.x - S(14);
                if (l != kAuto) {
                    ImFont* small = fonts().small_;
                    const TinyPack* pack = packOf(t, l);
                    const std::string side = pack->installed ? tr("tiny.downloaded") : fileSize(pack->bytes);
                    right -= textWidth(small, side.c_str());
                    drawTextFit(pl, small, ImVec2(right, a.y + (row - small->FontSize) * 0.5f), e.x - right, pack->installed ? col::kOk : col::kTextDim, side.c_str());
                }
                drawTextFit(pl, f, ImVec2(a.x + S(10), a.y + (row - f->FontSize) * 0.5f - S(1)), right - a.x - S(20), col::kText, label(l).c_str());
            }
        }
        ImGui::PopStyleVar();
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();
        if (!picked.empty()) {
            m_language = picked;
            if (ready(t, picked)) service.useTiny(picked);
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar(2);
    ImGui::PopID();
}

void SubtitleSpeech::drawProgress(SubtitleService& service, const TinyStatus& t) {
    if (t.step == TinyStatus::Step::Testing) {
        const ImVec2 p = ImGui::GetCursorPos();
        const float r = S(7);
        ImGui::SetCursorPos(ImVec2(p.x, p.y + S(2)));
        spinner(r, S(2));
        ImGui::SetCursorPos(ImVec2(p.x + r * 2 + S(8), p.y));
        note(tr("tiny.testing"), col::kText);
    } else {
        const uint64_t left = t.totalBytes > t.doneBytes ? t.totalBytes - t.doneBytes : 0;
        note(t.totalPacks > 1 ? trf("tiny.progress_all", t.donePacks, t.totalPacks, fileSize(left))
                              : trf("models.downloading", fileSize(t.doneBytes), fileSize(t.totalBytes)), col::kText);
        progressBar(t.totalBytes ? static_cast<float>(static_cast<double>(t.doneBytes) / static_cast<double>(t.totalBytes)) : 0.0f,
                    std::min(S(360), ImGui::GetContentRegionAvail().x), S(6));
    }
    if (button(tr("common.cancel"))) { m_useAfter.clear(); service.cancelTask(); }
}

void SubtitleSpeech::drawDownload(SubtitleService& service, const TinyStatus& t, const std::string& language) {
    const auto sized = [](const char* key, uint64_t bytes) { return trf(key, fileSize(bytes)); };
    if (!ready(t, language)) {
        const TinyPack* pack = language == kAuto ? nullptr : packOf(t, language);
        note(pack ? trf("tiny.need_pack", i18n::languageName(language)) : std::string(tr("tiny.need_program")), col::kText);
        if (const std::string others = pack ? names(pack->languages, language) : ""; !others.empty()) note(trf("tiny.together", others));
        if (pack && t.baseBytes) note(sized("tiny.with_program", t.baseBytes));
        if (!pack) note(tr("tiny.auto_hint"));
        if (wideButton(sized("tiny.download", toDownload(t, language)), ButtonStyle::Primary)) {
            m_useAfter = language;
            service.downloadTiny(language);
        }
        note(tr("tiny.until"));
        return;
    }
    if (!t.inUse) {   // tudo no lugar, mas ainda não vale: o teste falhou ou foi cancelado
        const bool failed = t.step == TinyStatus::Step::Failed;
        if (button(tr(failed ? "common.retry" : "tiny.use"), ButtonStyle::Primary)) {
            if (failed) { m_useAfter = language; service.downloadTiny(language); }
            else service.useTiny(language);
        }
        return;
    }
    if (language != kAuto) return;
    if (!t.missing.empty() && !packOf(t, t.missing)) {   // o detector conhece mais idiomas que os pacotes
        note(trf("tiny.unsupported", i18n::languageName(t.missing)), col::kWarn);
    } else if (!t.missing.empty()) {
        note(trf("tiny.missing", i18n::languageName(t.missing)), col::kWarn);
        if (wideButton(sized("tiny.download", toDownload(t, t.missing)), ButtonStyle::Primary)) service.downloadTiny(t.missing);   // continua no automático
    } else if (!t.detected.empty()) {
        note(trf("tiny.detected", i18n::languageName(t.detected)), col::kText);
    } else {
        note(tr("tiny.auto_hint"));
    }
}

void SubtitleSpeech::drawAll(SubtitleService& service, const TinyStatus& t, const std::string& language, bool busy) {
    if (t.missingBytes == 0) {
        if (!t.packs.empty()) note(tr("tiny.all_done"), col::kOk);
        return;
    }
    const std::string size = fileSize(t.missingBytes);
    ImGui::BeginDisabled(busy);
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * (busy ? 0.5f : 1.0f));
    if (wideButton(trf("tiny.all", size))) ImGui::OpenPopup("baixar-todos");
    ImGui::PopStyleVar();
    ImGui::EndDisabled();
    if (confirm("baixar-todos", tr("tiny.all_title"), trf("tiny.all_text", size), trf("tiny.download", size), ButtonStyle::Primary)) {
        if (!t.inUse) m_useAfter = language;
        service.downloadAllTiny();
    }
}

void SubtitleSpeech::drawInstalled(SubtitleService& service, const TinyStatus& t, bool busy) {
    if (t.installedBytes == 0) return;
    disclosure("baixados-abrir", trf("tiny.installed", fileSize(t.installedBytes)).c_str(), &m_open);
    if (!m_open) return;
    const std::string heard = !t.inUse ? "" : t.language == kAuto ? t.detected : t.language;
    const TinyPack* used = heard.empty() ? nullptr : packOf(t, heard);
    bool ask = false;
    ImFont* f = fonts().regular;
    ImGui::BeginDisabled(busy);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, S(4)));
    for (const TinyPack& p : t.packs) {
        if (!p.installed) continue;
        ImGui::PushID(p.id.c_str());
        const ImVec2 a = ImGui::GetCursorScreenPos();
        const float w = ImGui::GetContentRegionAvail().x, h = S(34);
        ImFont* small = fonts().small_;
        const bool own = used == &p;
        const std::string side = own ? tr("tiny.in_use") : fileSize(p.bytes);
        const float sideW = textWidth(small, side.c_str()), x = a.x + w - S(44) - sideW;
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const std::string all = i18n::capitalized(names(p.languages));
        const bool cut = drawTextFit(dl, f, ImVec2(a.x + S(4), a.y + (h - f->FontSize) * 0.5f - S(1)), x - a.x - S(16), col::kText, all.c_str());
        drawTextFit(dl, small, ImVec2(x, a.y + (h - small->FontSize) * 0.5f), sideW + 1, own ? col::kOk : col::kTextDim, side.c_str());
        ImGui::Dummy(ImVec2(w - S(36), h));
        if (cut && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) tooltip(all.c_str());
        if (!own) {
            ImGui::SameLine(0, 0);
            if (iconButton("apagar", Icon::Clear, S(34), h, tr("tiny.remove"))) { m_remove = p.id; ask = true; }
        }
        ImGui::PopID();
    }
    ImGui::PopStyleVar();
    if (t.inUse) note(tr("tiny.remove_in_use"));
    else if (button(tr("tiny.remove_all"))) { m_remove.clear(); ask = true; }
    ImGui::EndDisabled();

    if (ask) ImGui::OpenPopup("apagar-idiomas");
    std::string text = trf("tiny.remove_all_text", fileSize(t.installedBytes));
    for (const TinyPack& p : t.packs)
        if (p.id == m_remove) text = i18n::capitalized(names(p.languages)) + ". " + tr("tiny.remove_text");
    if (confirm("apagar-idiomas", tr(m_remove.empty() ? "tiny.remove_all_title" : "tiny.remove_title"), text, tr("tiny.remove"), ButtonStyle::Danger))
        service.removeTiny(m_remove);
}

} // namespace dfiptv::ui
