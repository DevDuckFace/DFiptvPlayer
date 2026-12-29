#pragma once
// A aparência da legenda, escolhida na Config. Vale para a Grade, as Abas e a tela cheia.

#include <imgui.h>

#include <algorithm>
#include <iterator>
#include <string>

namespace dfiptv::ui {

struct SubtitleStyle {
    enum Background { Black, Navy, Translucent, Outline };

    // Fontes que vêm com o Windows. Letra que a fonte não tem (chinês, por exemplo) sai na reserva do DirectWrite.
    static constexpr const char* kFonts[]       = {"Segoe UI", "Arial", "Verdana", "Trebuchet MS", "Georgia", "Consolas"};
    static constexpr const char* kSizes[]       = {"small", "medium", "large", "huge"};
    static constexpr float       kScale[]       = {0.8f, 1.0f, 1.3f, 1.65f};
    static constexpr const char* kColors[]      = {"white", "yellow", "green", "blue", "orange", "pink"};
    static constexpr ImU32       kInk[]         = {IM_COL32(255, 255, 255, 255), IM_COL32(255, 225, 77, 255), IM_COL32(126, 240, 142, 255),
                                                   IM_COL32(132, 214, 255, 255), IM_COL32(255, 183, 94, 255), IM_COL32(255, 170, 214, 255)};
    static constexpr const char* kBackgrounds[] = {"black", "navy", "translucent", "outline"};
    static constexpr ImU32       kFill[]        = {IM_COL32(9, 11, 15, 255), IM_COL32(20, 38, 74, 255), IM_COL32(9, 11, 15, 170), IM_COL32(0, 0, 0, 0)};

    int  font = 0;
    bool bold = true;
    int  size = 1;
    int  color = 0;
    int  background = Black;

    const char* family() const { return kFonts[font]; }
    float scale() const { return kScale[size]; }
    ImU32 ink() const { return kInk[color]; }
    ImU32 fill() const { return kFill[background]; }
    bool  outline() const { return background == Outline; }
    bool  operator==(const SubtitleStyle&) const = default;

    // Do config.json: o que não for conhecido vira o padrão.
    template <std::size_t N>
    static int indexOf(const char* const (&names)[N], const std::string& name, int fallback) {
        const auto it = std::find(std::begin(names), std::end(names), name);
        return it == std::end(names) ? fallback : static_cast<int>(it - std::begin(names));
    }
};

} // namespace dfiptv::ui
