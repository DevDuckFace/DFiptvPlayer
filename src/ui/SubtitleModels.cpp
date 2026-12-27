#include "ui/SubtitleModels.h"
#include "core/I18n.h"
#include "core/Util.h"
#include "ui/AppState.h"
#include "ui/FileDialog.h"
#include "ui/Fonts.h"
#include "ui/Theme.h"

#include <algorithm>
#include <cmath>
#include <filesystem>

namespace dfiptv::ui {

using subtitles::ModelKind;
using subtitles::ModelStatus;
using subtitles::RuntimeStatus;
using subtitles::SubtitleService;

namespace {

std::string fileName(const std::string& path) {
    return util::narrow(std::filesystem::path(util::widen(path)).filename().wstring());
}

std::string megabytes(uint64_t bytes) { return trf("models.size", (bytes + 500'000) / 1'000'000); }

// "2026-12-27" na ordem de cada idioma.
std::string localDate(const std::string& iso) {
    if (iso.size() != 10) return iso;
    const std::string y = iso.substr(0, 4), m = iso.substr(5, 2), d = iso.substr(8, 2);
    switch (i18n::language()) {
        case i18n::Lang::Pt: case i18n::Lang::Es: case i18n::Lang::Fr: case i18n::Lang::It: return d + "/" + m + "/" + y;
        case i18n::Lang::De: case i18n::Lang::Tr: case i18n::Lang::Ru: return d + "." + m + "." + y;
        default: return iso;
    }
}

void note(const std::string& text, ImU32 color) {
    ImGui::PushFont(fonts().small_);
    textWrapped(text.c_str(), color);
    ImGui::PopFont();
}

// Uma linha com a rodinha, o texto e, embaixo, o cancelar.
void working(const std::string& text, SubtitleService& service) {
    const ImVec2 p = ImGui::GetCursorPos();
    const float r = S(7);
    ImGui::SetCursorPos(ImVec2(p.x, p.y + S(2)));
    spinner(r, S(2));
    ImGui::SetCursorPos(ImVec2(p.x + r * 2 + S(8), p.y));
    note(text, col::kText);
    if (button(tr("common.cancel"))) service.cancelTask();
}

// Botões lado a lado enquanto couberem; o que não cabe desce.
void place(const char* label, bool first) {
    if (first) return;
    ImGui::SameLine(0, S(8));
    if (ImGui::GetContentRegionAvail().x < buttonWidth(label)) ImGui::NewLine();
}

} // namespace

void SubtitleModels::draw(SubtitleService& service, App& app, const char* target) {
    const bool busy = service.busy() || g_pickingFile;
    const ModelStatus translate = service.model(ModelKind::Translate), speech = service.model(ModelKind::Speech);
    // Um modelo que sumiu ou parou de abrir precisa ser visto.
    const std::string alert = translate.fallbackKey.empty() && speech.fallbackKey.empty() ? "" : translate.fallbackKey + "|" + speech.fallbackKey;
    if (alert != m_alert && !alert.empty()) m_open = true;
    m_alert = alert;

    // O título inteiro abre e fecha.
    ImFont* font = fonts().medium;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float h = S(30), w = ImGui::GetContentRegionAvail().x;
    if (ImGui::InvisibleButton("modelos-abrir", ImVec2(w, h))) m_open = !m_open;
    const bool hot = ImGui::IsItemHovered();
    if (hot) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 c(p.x + S(6), p.y + h * 0.5f);
    const float a = S(4), b = S(2);
    const ImVec2 closed[3] = {{c.x - b, c.y - a}, {c.x + b, c.y}, {c.x - b, c.y + a}}, open[3] = {{c.x - a, c.y - b}, {c.x, c.y + b}, {c.x + a, c.y - b}};
    dl->AddPolyline(m_open ? open : closed, 3, hot ? col::kText : col::kTextDim, 0, std::max(1.0f, S(1.6f)));
    drawTextFit(dl, font, ImVec2(p.x + S(20), p.y + (h - font->FontSize) * 0.5f - S(1)), w - S(20), col::kText, tr("models.title"));
    if (!m_open) {
        if (service.busy()) hint(tr("models.busy"));   // fechado no meio de um teste: continua à vista
        return;
    }

    hint(tr("models.hint"));
    ImGui::Dummy(ImVec2(0, 0));
    drawModel(service, ModelKind::Translate, app, target, busy);
    ImGui::Dummy(ImVec2(0, S(4)));
    drawModel(service, ModelKind::Speech, app, target, busy);
    ImGui::Dummy(ImVec2(0, S(4)));
    drawRuntime(service, busy);
}

void SubtitleModels::drawModel(SubtitleService& service, ModelKind kind, App& app, const char* target, bool busy) {
    using Test = ModelStatus::Test;
    const ModelStatus m = service.model(kind);
    ImGui::PushID(static_cast<int>(kind));
    ImGui::TextUnformatted(tr(kind == ModelKind::Translate ? "models.translate" : "models.speech"));
    textEllipsis(m.name.c_str(), ImGui::GetContentRegionAvail().x, col::kText);
    const bool own = !m.chosen.empty() && m.fallbackKey.empty();
    hint((std::string(tr(own ? "models.custom" : "models.default")) + " · " + megabytes(m.bytes)).c_str());

    if (!m.fallbackKey.empty()) note(trf(m.fallbackKey.c_str(), fileName(m.chosen)), col::kWarn);
    for (const auto& key : m.warningKeys) note(trf(key.c_str(), target), col::kWarn);
    if (m.test == Test::Testing) {
        working(trf("models.testing", fileName(m.testing)), service);
    } else {
        if (m.test == Test::Accepted && m.fallbackKey.empty()) note(tr("models.accepted"), col::kOk);
        if (m.test == Test::Rejected)
            note(trf("models.rejected", fileName(m.testing)) + " " + trf(m.reasonKey.c_str(), target) + " " + tr("models.kept"), col::kError);
        ImGui::BeginDisabled(busy);
        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * (busy ? 0.5f : 1.0f));
        if (button(tr("models.choose")))
            pickFile(app, {{tr("models.filter"), "*.gguf"}}, [&service, kind](const std::string& path) { service.chooseModel(kind, path); });
        if (!m.chosen.empty()) {
            place(tr("models.use_default"), false);
            if (button(tr("models.use_default"))) service.chooseModel(kind, "");
        }
        ImGui::PopStyleVar();
        ImGui::EndDisabled();
    }
    ImGui::PopID();
}

void SubtitleModels::drawRuntime(SubtitleService& service, bool busy) {
    using Step = RuntimeStatus::Step;
    const RuntimeStatus r = service.runtime();
    ImGui::PushID("llama");
    ImGui::TextUnformatted("llama.cpp");
    hint(tr("models.llama_hint"));
    const bool original = r.current == r.original;
    note(trf(original ? "models.version_original" : "models.version", r.current), col::kText);

    switch (r.step) {
        case Step::Checking: working(tr("models.finding"), service); break;
        case Step::Downloading:
            note(trf("models.downloading", megabytes(r.doneBytes), megabytes(r.foundBytes)), col::kText);
            progressBar(r.foundBytes ? static_cast<float>(static_cast<double>(r.doneBytes) / static_cast<double>(r.foundBytes)) : 0.0f,
                        std::min(S(320), ImGui::GetContentRegionAvail().x), S(6));
            if (button(tr("common.cancel"))) service.cancelTask();
            break;
        case Step::Testing: working(trf("models.updating", r.found), service); break;
        case Step::UpToDate: note(tr("models.up_to_date"), col::kOk); break;
        case Step::Available: note(trf("models.found", r.found, localDate(r.foundDate), megabytes(r.foundBytes)), col::kText); break;
        case Step::Updated: note(trf("models.updated", r.current), col::kOk); break;
        case Step::Failed: note(std::string(tr(r.reasonKey.c_str())) + " " + tr("models.kept"), col::kError); break;
        case Step::Idle: break;
    }
    if (r.step != Step::Checking && r.step != Step::Downloading && r.step != Step::Testing) {
        ImGui::BeginDisabled(busy);
        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * (busy ? 0.5f : 1.0f));
        if (r.step == Step::Available) {
            if (button(tr("models.download"), ButtonStyle::Primary)) service.downloadUpdate();
        } else if (button(tr("models.find"))) {
            service.findUpdate();
        }
        if (!original) {
            place(tr("models.restore"), false);
            if (button(tr("models.restore"))) service.restoreOriginal();
        }
        ImGui::PopStyleVar();
        ImGui::EndDisabled();
    }
    ImGui::PopID();
}

} // namespace dfiptv::ui
