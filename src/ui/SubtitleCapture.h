#pragma once
// Config > Legendas > Som de captação: volume e corte do fundo só no som que o modelo de fala ouve.
// Só desenha e repassa: quem guarda a escolha e a aplica é o SubtitleService.

#include "core/I18n.h"
#include "subtitles/SubtitleService.h"
#include "ui/Theme.h"

#include <algorithm>
#include <cmath>

namespace dfiptv::ui {

class SubtitleCapture {
public:
    void draw(subtitles::SubtitleService& service) {
        disclosure("captacao-abrir", tr("capture.title"), &m_open);
        if (!m_open) return;

        subtitles::CaptureSound sound = service.captureSound();
        bool changed = false;
        hint(tr("capture.hint"));
        ImGui::Dummy(ImVec2(0, 0));
        ImGui::TextUnformatted(tr("capture.volume"));
        const char* reset = tr("capture.default");
        const float room = ImGui::GetContentRegionAvail().x, gap = S(8), w = std::min(S(280), room);
        ImGui::SetNextItemWidth(w);
        int volume = sound.volume;
        if (ImGui::SliderInt("##captacao-volume", &volume, subtitles::kCaptureVolumeMin, subtitles::kCaptureVolumeMax, "%d%%", ImGuiSliderFlags_AlwaysClamp)) {
            int tens = static_cast<int>(std::lround(volume / 10.0)) * 10;
            // As setas do teclado andam menos de 10 por vez: sem isto, o arredondamento as prenderia.
            if (tens == sound.volume && !ImGui::IsMouseDown(ImGuiMouseButton_Left) && !ImGui::GetIO().WantTextInput) tens += volume > sound.volume ? 10 : -10;
            tens = std::clamp(tens, subtitles::kCaptureVolumeMin, subtitles::kCaptureVolumeMax);
            changed = tens != sound.volume;
            sound.volume = tens;
        }
        fieldBorder();
        if (w + gap + buttonWidth(reset) <= room) ImGui::SameLine(0, gap);
        const bool standard = sound.volume == subtitles::CaptureSound{}.volume;
        ImGui::BeginDisabled(standard);
        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * (standard ? 0.5f : 1.0f));
        if (button(reset)) { sound.volume = subtitles::CaptureSound{}.volume; changed = true; }
        ImGui::PopStyleVar();
        ImGui::EndDisabled();
        ImGui::Dummy(ImVec2(0, 0));
        ImGui::TextUnformatted(tr("capture.background"));
        hint(tr("capture.background_hint"));
        const char* options[] = {tr("look.no"), tr("look.yes")};
        int cut = sound.cutBackground ? 1 : 0;
        if (segmented("captacao-fundo", options, 2, &cut)) { sound.cutBackground = cut == 1; changed = true; }
        ImGui::Dummy(ImVec2(0, 0));
        if (changed) service.setCaptureSound(sound);
    }

private:
    bool m_open = false;
};

} // namespace dfiptv::ui
