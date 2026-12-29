#include "ui/SubtitleLook.h"
#include "ui/AppState.h"
#include "ui/Theme.h"

namespace dfiptv::ui {

bool SubtitleLook::draw(SubtitleStyle& style) {
    disclosure("aparencia-abrir", tr("look.title"), &m_open);
    if (!m_open) return false;

    const SubtitleStyle before = style;
    hint(tr("look.hint"));
    m_sample.draw(style, tr("look.sample"), ImGui::GetContentRegionAvail().x);
    ImGui::Dummy(ImVec2(0, 0));
    // Dois campos por linha, para a amostra continuar à vista; em pouco espaço, um embaixo do outro.
    const float w = S(280), gap = S(24);
    const bool pairs = ImGui::GetContentRegionAvail().x >= w * 2 + gap;
    bool second = false;
    const auto field = [&](const char* label, auto&& control) {
        if (second && pairs) ImGui::SameLine(0, gap);
        ImGui::BeginGroup();
        ImGui::TextUnformatted(label);
        control();
        ImGui::Dummy(ImVec2(w, 0));
        ImGui::EndGroup();
        second = !second;
    };
    field(tr("look.font"), [&] { dropdown("letra", SubtitleStyle::kFonts, IM_ARRAYSIZE(SubtitleStyle::kFonts), &style.font, w); });
    field(tr("look.size"), [&] {
        const char* options[] = {tr("look.size_small"), tr("look.size_medium"), tr("look.size_large"), tr("look.size_huge")};
        dropdown("tamanho", options, IM_ARRAYSIZE(options), &style.size, w);
    });
    field(tr("look.color"), [&] {
        const char* options[] = {tr("look.white"), tr("look.yellow"), tr("look.green"), tr("look.blue"), tr("look.orange"), tr("look.pink")};
        dropdown("cor", options, IM_ARRAYSIZE(options), &style.color, w);
    });
    field(tr("look.background"), [&] {
        const char* options[] = {tr("look.bg_black"), tr("look.bg_navy"), tr("look.bg_translucent"), tr("look.bg_outline")};
        dropdown("fundo", options, IM_ARRAYSIZE(options), &style.background, w);
    });
    field(tr("look.bold"), [&] {
        const char* options[] = {tr("look.no"), tr("look.yes")};
        int bold = style.bold ? 1 : 0;
        if (segmented("negrito", options, IM_ARRAYSIZE(options), &bold)) style.bold = bold == 1;
    });
    if (style != SubtitleStyle{}) {
        if (button(tr("look.reset"))) style = {};
    }
    return style != before;
}

} // namespace dfiptv::ui
