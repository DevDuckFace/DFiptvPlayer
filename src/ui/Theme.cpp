#include "ui/Theme.h"
#include "ui/Fonts.h"
#include "ui/ScriptText.h"
#include "ui/Args.h"
#include "core/I18n.h"

#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <set>
#include <string>

namespace dfiptv::ui {

namespace {
float g_scale = 1.0f;
ImVec4 toVec4(ImU32 c) { return ImGui::ColorConvertU32ToFloat4(c); }

// Fim da parte visível de um rótulo ("texto##id").
const char* labelEnd(const char* s) {
    while (*s && !(s[0] == '#' && s[1] == '#')) ++s;
    return s;
}
} // namespace

float S(float v) { return std::floor(v * g_scale + 0.5f); }
float uiScale() { return g_scale; }

ImU32 mixColor(ImU32 a, ImU32 b, float t) {
    const ImVec4 x = toVec4(a), y = toVec4(b);
    return ImGui::ColorConvertFloat4ToU32(ImVec4(x.x + (y.x - x.x) * t, x.y + (y.y - x.y) * t,
                                                 x.z + (y.z - x.z) * t, x.w + (y.w - x.w) * t));
}

float animate(ImGuiID id, bool on, float ms) {
    float* v = ImGui::GetStateStorage()->GetFloatRef(id ^ 0x5BD1E995u, on ? 1.0f : 0.0f);
    const float step = ImGui::GetIO().DeltaTime * 1000.0f / ms;
    *v = on ? std::min(1.0f, *v + step) : std::max(0.0f, *v - step);
    return *v;
}

void applyTheme(float scale) {
    g_scale = std::clamp(scale, 0.75f, 3.0f);
    ImGuiStyle& s = ImGui::GetStyle();
    s = ImGuiStyle();

    // Cantos: 6 em controles, 10 em cards e painéis. Espaços: 4/8/12/16/24.
    s.WindowRounding = s.ChildRounding = s.PopupRounding = S(10);
    s.FrameRounding = s.GrabRounding = s.TabRounding = s.ScrollbarRounding = S(6);
    s.WindowBorderSize = s.FrameBorderSize = 0.0f;
    s.ChildBorderSize = s.PopupBorderSize = 1.0f;
    s.WindowPadding    = ImVec2(S(16), S(16));
    s.FramePadding     = ImVec2(S(12), S(8));
    s.CellPadding      = ImVec2(S(8), S(4));
    s.ItemSpacing      = ImVec2(S(8), S(8));
    s.ItemInnerSpacing = ImVec2(S(8), S(4));
    s.ScrollbarSize    = S(10);
    s.GrabMinSize      = S(14);
    s.DisabledAlpha    = 0.45f;
    s.WindowMinSize    = ImVec2(1, 1);
    s.HoverDelayShort  = 0.35f;

    ImVec4* c = s.Colors;
    c[ImGuiCol_Text]                 = toVec4(col::kText);
    c[ImGuiCol_TextDisabled]         = toVec4(col::kTextDim);
    c[ImGuiCol_WindowBg]             = toVec4(col::kBg);
    c[ImGuiCol_ChildBg]              = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_PopupBg]              = toVec4(col::kCard);
    c[ImGuiCol_Border]               = toVec4(col::kBorder);
    c[ImGuiCol_BorderShadow]         = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_FrameBg]              = toVec4(col::kField);
    c[ImGuiCol_FrameBgHovered]       = toVec4(col::kCardHover);
    c[ImGuiCol_FrameBgActive]        = toVec4(col::kCardHover);
    c[ImGuiCol_ScrollbarBg]          = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_ScrollbarGrab]        = toVec4(col::kBorder);
    c[ImGuiCol_ScrollbarGrabHovered] = toVec4(col::kOutline);
    c[ImGuiCol_ScrollbarGrabActive]  = toVec4(col::kTextDim);
    c[ImGuiCol_CheckMark]            = toVec4(col::kAccentHover);
    c[ImGuiCol_SliderGrab]           = toVec4(col::kAccent);
    c[ImGuiCol_SliderGrabActive]     = toVec4(col::kAccentHover);
    c[ImGuiCol_Button]               = toVec4(col::kCard);
    c[ImGuiCol_ButtonHovered]        = toVec4(col::kCardHover);
    c[ImGuiCol_ButtonActive]         = toVec4(col::kSelected);
    c[ImGuiCol_Header]               = toVec4(col::kSelected);
    c[ImGuiCol_HeaderHovered]        = toVec4(col::kCardHover);
    c[ImGuiCol_HeaderActive]         = toVec4(col::kSelected);
    c[ImGuiCol_Separator]            = toVec4(col::kBorder);
    c[ImGuiCol_TextSelectedBg]       = toVec4(col::kAccentDim);
    c[ImGuiCol_NavCursor]            = toVec4(col::kAccentHover);
    c[ImGuiCol_ModalWindowDimBg]     = ImVec4(0.02f, 0.03f, 0.05f, 0.70f);
}

void drawIcon(ImDrawList* dl, Icon icon, ImVec2 c, float size, ImU32 color) {
    const float r  = size * 0.5f;      // half extent
    const float th = std::max(1.4f, size * 0.09f);

    switch (icon) {
        case Icon::Following: {
            // Heart: two lobes and a point.
            const float lobe = r * 0.46f;
            dl->AddCircleFilled(ImVec2(c.x - lobe * 0.92f, c.y - lobe * 0.42f), lobe, color, 16);
            dl->AddCircleFilled(ImVec2(c.x + lobe * 0.92f, c.y - lobe * 0.42f), lobe, color, 16);
            dl->AddTriangleFilled(ImVec2(c.x - r * 0.92f, c.y - r * 0.06f),
                                  ImVec2(c.x + r * 0.92f, c.y - r * 0.06f),
                                  ImVec2(c.x,             c.y + r * 0.92f), color);
            break;
        }
        case Icon::Browse: {
            // Compass: ring plus a needle.
            dl->AddCircle(c, r * 0.92f, color, 20, th);
            dl->AddTriangleFilled(ImVec2(c.x + r * 0.44f, c.y - r * 0.44f),
                                  ImVec2(c.x - r * 0.10f, c.y + r * 0.10f),
                                  ImVec2(c.x + r * 0.10f, c.y + r * 0.30f), color);
            dl->AddTriangleFilled(ImVec2(c.x - r * 0.44f, c.y + r * 0.44f),
                                  ImVec2(c.x + r * 0.10f, c.y - r * 0.10f),
                                  ImVec2(c.x - r * 0.10f, c.y - r * 0.30f), color);
            break;
        }
        case Icon::Vods: {
            // Film strip: a frame with perforations down both sides.
            const ImVec2 a(c.x - r * 0.95f, c.y - r * 0.72f);
            const ImVec2 b(c.x + r * 0.95f, c.y + r * 0.72f);
            dl->AddRect(a, b, color, 2.0f, 0, th);
            const float hole = r * 0.15f;
            for (int i = -1; i <= 1; ++i) {
                const float y = c.y + i * r * 0.42f;
                dl->AddRectFilled(ImVec2(a.x + hole * 0.6f, y - hole * 0.5f),
                                  ImVec2(a.x + hole * 1.9f, y + hole * 0.5f), color);
                dl->AddRectFilled(ImVec2(b.x - hole * 1.9f, y - hole * 0.5f),
                                  ImVec2(b.x - hole * 0.6f, y + hole * 0.5f), color);
            }
            break;
        }
        case Icon::Recovery: {
            // Clock face with an arrow sweeping back: restoring the past.
            dl->PathClear();
            dl->PathArcTo(c, r * 0.82f, IM_PI * 0.35f, IM_PI * 1.85f, 24);
            dl->PathStroke(color, ImDrawFlags_None, th);
            // Arrow head at the open end of the arc.
            const ImVec2 tip(c.x + std::cos(IM_PI * 0.35f) * r * 0.82f,
                             c.y + std::sin(IM_PI * 0.35f) * r * 0.82f);
            dl->AddTriangleFilled(ImVec2(tip.x + r * 0.28f, tip.y - r * 0.05f),
                                  ImVec2(tip.x - r * 0.10f, tip.y - r * 0.30f),
                                  ImVec2(tip.x - r * 0.05f, tip.y + r * 0.28f), color);
            // Hands.
            dl->AddLine(c, ImVec2(c.x, c.y - r * 0.44f), color, th);
            dl->AddLine(c, ImVec2(c.x + r * 0.34f, c.y), color, th);
            break;
        }
        case Icon::Downloads: {
            // Arrow pointing into a tray.
            dl->AddLine(ImVec2(c.x, c.y - r * 0.85f), ImVec2(c.x, c.y + r * 0.12f), color, th);
            dl->AddTriangleFilled(ImVec2(c.x - r * 0.42f, c.y + r * 0.02f),
                                  ImVec2(c.x + r * 0.42f, c.y + r * 0.02f),
                                  ImVec2(c.x,             c.y + r * 0.52f), color);
            dl->AddLine(ImVec2(c.x - r * 0.80f, c.y + r * 0.78f),
                        ImVec2(c.x + r * 0.80f, c.y + r * 0.78f), color, th);
            break;
        }
        case Icon::Watching: {
            // Monitor with a play mark.
            const ImVec2 a(c.x - r * 0.95f, c.y - r * 0.80f);
            const ImVec2 b(c.x + r * 0.95f, c.y + r * 0.42f);
            dl->AddRect(a, b, color, 2.5f, 0, th);
            dl->AddTriangleFilled(ImVec2(c.x - r * 0.20f, c.y - r * 0.42f),
                                  ImVec2(c.x + r * 0.34f, c.y - r * 0.19f),
                                  ImVec2(c.x - r * 0.20f, c.y + r * 0.04f), color);
            dl->AddLine(ImVec2(c.x - r * 0.45f, c.y + r * 0.82f),
                        ImVec2(c.x + r * 0.45f, c.y + r * 0.82f), color, th);
            break;
        }
        case Icon::Settings: {
            // Engrenagem: contorno com 8 dentes largos e o furo no meio.
            constexpr int kTeeth = 8;
            const float step = 2.0f * IM_PI / kTeeth, in = r * 0.70f, out = r * 0.98f;
            for (int i = 0; i < kTeeth; ++i) {
                const float a = i * step;
                const float at[4] = {a - step * 0.30f, a - step * 0.19f, a + step * 0.19f, a + step * 0.30f};
                for (int k = 0; k < 4; ++k) {
                    const float rad = (k == 1 || k == 2) ? out : in;
                    dl->PathLineTo(ImVec2(c.x + std::cos(at[k]) * rad, c.y + std::sin(at[k]) * rad));
                }
            }
            dl->PathStroke(color, ImDrawFlags_Closed, th);
            dl->AddCircle(c, r * 0.30f, color, 16, th);
            break;
        }
        case Icon::Logs: {
            // Ruled lines, like a log file.
            for (int i = -1; i <= 1; ++i) {
                const float y     = c.y + i * r * 0.50f;
                const float right = (i == 1) ? r * 0.30f : r * 0.85f;
                dl->AddLine(ImVec2(c.x - r * 0.85f, y), ImVec2(c.x + right, y), color, th);
            }
            break;
        }
        case Icon::About: {
            dl->AddCircle(c, r * 0.90f, color, 20, th);
            dl->AddCircleFilled(ImVec2(c.x, c.y - r * 0.42f), th * 0.62f, color, 8);
            dl->AddLine(ImVec2(c.x, c.y - r * 0.10f), ImVec2(c.x, c.y + r * 0.48f), color, th);
            break;
        }

        // --- player / chrome controls ---------------------------------------
        case Icon::Menu: {
            for (int i = -1; i <= 1; ++i) {
                const float y = c.y + i * r * 0.55f;
                dl->AddLine(ImVec2(c.x - r * 0.80f, y), ImVec2(c.x + r * 0.80f, y), color, th);
            }
            break;
        }
        case Icon::ChevronLeft:
        case Icon::ChevronRight:
        case Icon::ChevronUp: {
            const ImVec2 dir = icon == Icon::ChevronLeft  ? ImVec2(-1, 0)
                             : icon == Icon::ChevronRight ? ImVec2( 1, 0)
                                                          : ImVec2( 0,-1);
            // Perpendicular to the pointing direction.
            const ImVec2 side(-dir.y, dir.x);
            const ImVec2 tip(c.x + dir.x * r * 0.30f, c.y + dir.y * r * 0.30f);
            const ImVec2 back(c.x - dir.x * r * 0.30f, c.y - dir.y * r * 0.30f);
            const ImVec2 pts[3] = {
                ImVec2(back.x + side.x * r * 0.60f, back.y + side.y * r * 0.60f),
                tip,
                ImVec2(back.x - side.x * r * 0.60f, back.y - side.y * r * 0.60f),
            };
            dl->AddPolyline(pts, 3, color, ImDrawFlags_None, th * 1.15f);
            break;
        }
        case Icon::Play: {
            dl->AddTriangleFilled(ImVec2(c.x - r * 0.50f, c.y - r * 0.70f),
                                  ImVec2(c.x + r * 0.72f, c.y),
                                  ImVec2(c.x - r * 0.50f, c.y + r * 0.70f), color);
            break;
        }
        case Icon::Pause: {
            const float w = r * 0.26f;
            dl->AddRectFilled(ImVec2(c.x - r * 0.52f, c.y - r * 0.68f),
                              ImVec2(c.x - r * 0.52f + w, c.y + r * 0.68f), color, 1.0f);
            dl->AddRectFilled(ImVec2(c.x + r * 0.52f - w, c.y - r * 0.68f),
                              ImVec2(c.x + r * 0.52f, c.y + r * 0.68f), color, 1.0f);
            break;
        }
        case Icon::Back5:
        case Icon::Forward5: {
            const float s = (icon == Icon::Forward5) ? 1.0f : -1.0f;
            // ImGui's anti-aliasing fringe expects clockwise winding, so the
            // top and bottom vertices swap when the arrows point left.
            const float top = c.y - s * r * 0.56f;
            const float bot = c.y + s * r * 0.56f;
            for (int i = 0; i < 2; ++i) {
                const float x0 = c.x + s * (-r * 0.80f + i * r * 0.78f);
                dl->AddTriangleFilled(ImVec2(x0, top), ImVec2(x0 + s * r * 0.80f, c.y),
                                      ImVec2(x0, bot), color);
            }
            break;
        }
        case Icon::Reload: {
            dl->PathClear();
            dl->PathArcTo(c, r * 0.70f, -IM_PI * 0.35f, IM_PI * 1.35f, 24);
            dl->PathStroke(color, ImDrawFlags_None, th);
            const ImVec2 tip(c.x + std::cos(-IM_PI * 0.35f) * r * 0.70f,
                             c.y + std::sin(-IM_PI * 0.35f) * r * 0.70f);
            dl->AddTriangleFilled(ImVec2(tip.x + r * 0.34f, tip.y + r * 0.02f),
                                  ImVec2(tip.x - r * 0.24f, tip.y - r * 0.26f),
                                  ImVec2(tip.x - r * 0.02f, tip.y + r * 0.34f), color);
            break;
        }
        case Icon::Stop: {
            dl->AddRectFilled(ImVec2(c.x - r * 0.55f, c.y - r * 0.55f),
                              ImVec2(c.x + r * 0.55f, c.y + r * 0.55f), color, 2.0f);
            break;
        }
        case Icon::Captions:
        case Icon::CaptionsOff: {
            const bool on = icon == Icon::Captions;
            const ImVec2 a(c.x - r * 1.05f, c.y - r * 0.78f), b(c.x + r * 1.05f, c.y + r * 0.78f);
            if (on) dl->AddRectFilled(a, b, color, r * 0.32f);
            else dl->AddRect(a, b, color, r * 0.32f, 0, th);
            // Duas linhas de texto, como numa legenda.
            const ImU32 ink = on ? col::kBg : color;
            const float h = std::max(1.0f, th * 0.55f);
            const auto dash = [&](float x0, float x1, float y) { dl->AddRectFilled(ImVec2(c.x + r * x0, c.y + r * y - h), ImVec2(c.x + r * x1, c.y + r * y + h), ink); };
            dash(-0.68f, -0.22f, 0.02f);
            dash( 0.02f,  0.68f, 0.02f);
            dash(-0.68f,  0.20f, 0.42f);
            dash( 0.42f,  0.68f, 0.42f);
            break;
        }
        case Icon::Chat:
        case Icon::ChatOff: {
            const ImVec2 a(c.x - r * 0.85f, c.y - r * 0.70f);
            const ImVec2 b(c.x + r * 0.85f, c.y + r * 0.40f);
            dl->AddRect(a, b, color, 3.0f, 0, th);
            dl->AddTriangleFilled(ImVec2(c.x - r * 0.45f, b.y - th * 0.5f),
                                  ImVec2(c.x - r * 0.05f, b.y - th * 0.5f),
                                  ImVec2(c.x - r * 0.50f, c.y + r * 0.85f), color);
            if (icon == Icon::ChatOff) {
                dl->AddLine(ImVec2(c.x - r * 0.95f, c.y - r * 0.95f),
                            ImVec2(c.x + r * 0.95f, c.y + r * 0.95f), color, th);
            } else {
                for (int i = -1; i <= 1; ++i)
                    dl->AddCircleFilled(ImVec2(c.x + i * r * 0.40f, c.y - r * 0.15f),
                                        th * 0.65f, color, 8);
            }
            break;
        }
        case Icon::Theater: {
            const ImVec2 a(c.x - r * 0.95f, c.y - r * 0.62f);
            const ImVec2 b(c.x + r * 0.95f, c.y + r * 0.62f);
            dl->AddRect(a, b, color, 2.0f, 0, th);
            // Video area filled, chat column left open on the right.
            dl->AddRectFilled(ImVec2(a.x + th * 1.6f, a.y + th * 1.6f),
                              ImVec2(c.x + r * 0.30f, b.y - th * 1.6f), color, 1.0f);
            break;
        }
        case Icon::Fullscreen:
        case Icon::FullscreenExit: {
            // Each corner is an L. Entering puts the brackets in the corners,
            // leaving pulls them in and flips them, as every player does.
            const bool  exitIcon = (icon == Icon::FullscreenExit);
            const float rr    = r * 0.80f;
            const float arm   = rr * 0.62f;
            const float sign  = exitIcon ? -1.0f : 1.0f;
            const float inset = exitIcon ? arm : 0.0f;
            const float corners[4][2] = {{-1, -1}, {1, -1}, {-1, 1}, {1, 1}};
            for (const auto& k : corners) {
                const float px = c.x + k[0] * (rr - inset);
                const float py = c.y + k[1] * (rr - inset);
                dl->AddLine(ImVec2(px, py), ImVec2(px - k[0] * arm * sign, py), color, th);
                dl->AddLine(ImVec2(px, py), ImVec2(px, py - k[1] * arm * sign), color, th);
            }
            break;
        }
        case Icon::Volume:
        case Icon::VolumeMute: {
            // Speaker body: a small box and a flared cone.
            const ImVec2 cone[4] = {
                ImVec2(c.x - r * 0.85f, c.y - r * 0.28f),
                ImVec2(c.x - r * 0.45f, c.y - r * 0.28f),
                ImVec2(c.x - r * 0.05f, c.y - r * 0.70f),
                ImVec2(c.x - r * 0.05f, c.y + r * 0.70f),
            };
            dl->AddRectFilled(cone[0], ImVec2(cone[1].x, c.y + r * 0.28f), color);
            dl->AddTriangleFilled(cone[1], cone[2], cone[3], color);
            dl->AddTriangleFilled(cone[1], cone[3], ImVec2(cone[1].x, c.y + r * 0.28f), color);
            if (icon == Icon::VolumeMute) {
                const ImVec2 x0(c.x + r * 0.50f, c.y);
                const float  k = r * 0.32f;
                dl->AddLine(ImVec2(x0.x - k, x0.y - k), ImVec2(x0.x + k, x0.y + k), color, th);
                dl->AddLine(ImVec2(x0.x + k, x0.y - k), ImVec2(x0.x - k, x0.y + k), color, th);
            } else {
                for (int i = 1; i <= 2; ++i) {
                    dl->PathClear();
                    dl->PathArcTo(ImVec2(c.x - r * 0.05f, c.y), r * (0.30f + 0.34f * i),
                                  -IM_PI * 0.28f, IM_PI * 0.28f, 10);
                    dl->PathStroke(color, ImDrawFlags_None, th);
                }
            }
            break;
        }
        case Icon::Send: {
            // Paper plane pointing right.
            const ImVec2 nose(c.x + r * 0.90f, c.y);
            const ImVec2 top(c.x - r * 0.85f, c.y - r * 0.75f);
            const ImVec2 bot(c.x - r * 0.85f, c.y + r * 0.75f);
            const ImVec2 notch(c.x - r * 0.45f, c.y);
            dl->AddTriangleFilled(top, nose, notch, color);
            dl->AddTriangleFilled(notch, nose, bot, color);
            break;
        }
        case Icon::Clear: {
            // Trash can: lid, handle and a tapered bin.
            dl->AddLine(ImVec2(c.x - r * 0.80f, c.y - r * 0.55f),
                        ImVec2(c.x + r * 0.80f, c.y - r * 0.55f), color, th);
            dl->AddLine(ImVec2(c.x - r * 0.25f, c.y - r * 0.80f),
                        ImVec2(c.x + r * 0.25f, c.y - r * 0.80f), color, th);
            const ImVec2 bin[4] = {
                ImVec2(c.x - r * 0.58f, c.y - r * 0.40f),
                ImVec2(c.x - r * 0.45f, c.y + r * 0.85f),
                ImVec2(c.x + r * 0.45f, c.y + r * 0.85f),
                ImVec2(c.x + r * 0.58f, c.y - r * 0.40f),
            };
            dl->AddPolyline(bin, 4, color, ImDrawFlags_None, th);
            dl->AddLine(ImVec2(c.x, c.y - r * 0.15f), ImVec2(c.x, c.y + r * 0.60f), color, th);
            break;
        }
        case Icon::Emote: {
            dl->AddCircle(c, r * 0.88f, color, 24, th);
            dl->AddCircleFilled(ImVec2(c.x - r * 0.32f, c.y - r * 0.22f), th * 0.85f, color, 8);
            dl->AddCircleFilled(ImVec2(c.x + r * 0.32f, c.y - r * 0.22f), th * 0.85f, color, 8);
            dl->PathClear();
            dl->PathArcTo(ImVec2(c.x, c.y + r * 0.02f), r * 0.46f, IM_PI * 0.18f, IM_PI * 0.82f, 12);
            dl->PathStroke(color, ImDrawFlags_None, th);
            break;
        }
        case Icon::Reply: {
            // Arrow head pointing left with a tail that curves down.
            dl->AddTriangleFilled(ImVec2(c.x - r * 0.90f, c.y - r * 0.30f),
                                  ImVec2(c.x - r * 0.30f, c.y - r * 0.80f),
                                  ImVec2(c.x - r * 0.30f, c.y + r * 0.20f), color);
            dl->PathClear();
            dl->PathLineTo(ImVec2(c.x - r * 0.35f, c.y - r * 0.30f));
            dl->PathLineTo(ImVec2(c.x + r * 0.20f, c.y - r * 0.30f));
            dl->PathArcTo(ImVec2(c.x + r * 0.20f, c.y + r * 0.20f), r * 0.50f,
                          -IM_PI * 0.5f, IM_PI * 0.5f, 12);
            dl->PathStroke(color, ImDrawFlags_None, th);
            break;
        }
        case Icon::Grid: {
            const float g = r * 0.16f;   // half gap between cells
            const float e = r * 0.86f;   // outer extent
            for (int sx = -1; sx <= 1; sx += 2)
                for (int sy = -1; sy <= 1; sy += 2) {
                    const ImVec2 p0(c.x + (sx < 0 ? -e : g), c.y + (sy < 0 ? -e : g));
                    const ImVec2 p1(c.x + (sx < 0 ? -g : e), c.y + (sy < 0 ? -g : e));
                    dl->AddRectFilled(p0, p1, color, 1.5f);
                }
            break;
        }
        case Icon::Tabs: {
            const ImVec2 a(c.x - r * 0.90f, c.y - r * 0.45f);
            const ImVec2 b(c.x + r * 0.90f, c.y + r * 0.80f);
            dl->AddRect(a, b, color, 2.0f, 0, th);
            // Selected tab filled, the next one outlined.
            dl->AddRectFilled(ImVec2(a.x, c.y - r * 0.85f), ImVec2(c.x - r * 0.10f, a.y + th),
                              color, 1.5f, ImDrawFlags_RoundCornersTop);
            dl->AddRect(ImVec2(c.x + r * 0.05f, c.y - r * 0.80f), ImVec2(b.x - r * 0.25f, a.y),
                        color, 1.5f, ImDrawFlags_RoundCornersTop, th * 0.8f);
            break;
        }
        case Icon::Search: {
            const ImVec2 o(c.x - r * 0.18f, c.y - r * 0.18f);
            dl->AddCircle(o, r * 0.56f, color, 20, th);
            dl->AddLine(ImVec2(o.x + r * 0.42f, o.y + r * 0.42f), ImVec2(c.x + r * 0.80f, c.y + r * 0.80f), color, th * 1.2f);
            break;
        }
        case Icon::More: {
            for (int i = -1; i <= 1; ++i) dl->AddCircleFilled(ImVec2(c.x + i * r * 0.62f, c.y), r * 0.17f, color, 12);
            break;
        }
        case Icon::Check: {
            const ImVec2 p[3] = {{c.x - r * 0.62f, c.y + r * 0.02f}, {c.x - r * 0.16f, c.y + r * 0.46f}, {c.x + r * 0.66f, c.y - r * 0.46f}};
            dl->AddPolyline(p, 3, color, ImDrawFlags_None, th * 1.25f);
            break;
        }
        case Icon::Plus: {
            dl->AddLine(ImVec2(c.x - r * 0.62f, c.y), ImVec2(c.x + r * 0.62f, c.y), color, th * 1.1f);
            dl->AddLine(ImVec2(c.x, c.y - r * 0.62f), ImVec2(c.x, c.y + r * 0.62f), color, th * 1.1f);
            break;
        }
        case Icon::List: {
            for (int i = -1; i <= 1; ++i) {
                const float y = c.y + i * r * 0.58f;
                dl->AddCircleFilled(ImVec2(c.x - r * 0.72f, y), th * 0.75f, color, 10);
                dl->AddLine(ImVec2(c.x - r * 0.34f, y), ImVec2(c.x + r * 0.84f, y), color, th);
            }
            break;
        }
        case Icon::Radio: {
            // Aparelho de rádio: caixa, alto-falante, dial e antena.
            const ImVec2 a(c.x - r * 0.88f, c.y - r * 0.30f), b(c.x + r * 0.88f, c.y + r * 0.72f);
            dl->AddRect(a, b, color, r * 0.18f, 0, th);
            dl->AddCircle(ImVec2(c.x - r * 0.36f, c.y + r * 0.21f), r * 0.26f, color, 18, th);
            dl->AddLine(ImVec2(c.x + r * 0.16f, c.y + r * 0.06f), ImVec2(c.x + r * 0.62f, c.y + r * 0.06f), color, th);
            dl->AddLine(ImVec2(c.x + r * 0.16f, c.y + r * 0.36f), ImVec2(c.x + r * 0.62f, c.y + r * 0.36f), color, th);
            dl->AddLine(ImVec2(c.x - r * 0.55f, a.y), ImVec2(c.x + r * 0.55f, c.y - r * 0.85f), color, th);
            break;
        }
        case Icon::Close: {
            const float k = r * 0.62f;
            dl->AddLine(ImVec2(c.x - k, c.y - k), ImVec2(c.x + k, c.y + k), color, th);
            dl->AddLine(ImVec2(c.x + k, c.y - k), ImVec2(c.x - k, c.y + k), color, th);
            break;
        }
    }
}

// ---------------------------------------------------------------------------
// Texto
// ---------------------------------------------------------------------------
namespace {

// --test-log-cuts: anota cada texto cortado, para conferir as traduções.
void logCut(const char* text, const char* end) {
    static const bool on = hasArg(L"--test-log-cuts");
    static std::set<std::string> seen;
    if (!end) end = text + std::strlen(text);
    if (on && seen.emplace(text, end).second) LOG_I("cortado: " + std::string(text, end));
}

} // namespace

bool drawTextFit(ImDrawList* dl, ImFont* font, ImVec2 pos, float maxW, ImU32 color,
                 const char* text, const char* end) {
    if (!end) end = text + std::strlen(text);
    color = ImGui::GetColorU32(color);
    pos = ImVec2(std::floor(pos.x), std::floor(pos.y));
    if (needsShaping(font, text, end)) {
        const ShapedText& t = shapedText(font, text, end, maxW, false);
        drawShaped(dl, t, pos, color);
        if (t.cut) logCut(text, end);
        return t.cut;
    }
    const float fs = font->FontSize;
    if (font->CalcTextSizeA(fs, FLT_MAX, 0.0f, text, end).x <= maxW) {
        dl->AddText(font, fs, pos, color, text, end);
        return false;
    }
    logCut(text, end);
    const float dots = font->CalcTextSizeA(fs, FLT_MAX, 0.0f, "\u2026").x;
    const char* rest = nullptr;
    const float w = font->CalcTextSizeA(fs, std::max(0.0f, maxW - dots), 0.0f, text, end, &rest).x;
    dl->AddText(font, fs, pos, color, text, rest);
    dl->AddText(font, fs, ImVec2(pos.x + w, pos.y), color, "\u2026");
    return true;
}

float textWidth(ImFont* font, const char* text, const char* end) {
    if (needsShaping(font, text, end)) return shapedText(font, text, end, FLT_MAX, false).width;
    return font->CalcTextSizeA(font->FontSize, FLT_MAX, 0.0f, text, end).x;
}

void textWrapped(const char* text, ImU32 color, float width) {
    ImFont* f = ImGui::GetFont();
    if (width <= 0.0f) width = ImGui::GetContentRegionAvail().x;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    color = ImGui::GetColorU32(color);
    if (needsShaping(f, text, nullptr)) {
        const ShapedText& t = shapedText(f, text, nullptr, width, true);
        drawShaped(ImGui::GetWindowDrawList(), t, p, color);
        ImGui::Dummy(ImVec2(t.width, t.height));
        return;
    }
    const ImVec2 size = f->CalcTextSizeA(f->FontSize, FLT_MAX, width, text);
    ImGui::GetWindowDrawList()->AddText(f, f->FontSize, p, color, text, nullptr, width);
    ImGui::Dummy(size);
}

void tooltip(const char* text) {
    if (!ImGui::BeginTooltip()) return;
    ImFont* f = ImGui::GetFont();
    textWrapped(text, col::kText, std::min(textWidth(f, text) + 1.0f, S(420)));
    ImGui::EndTooltip();
}

void textEllipsis(const char* text, float maxWidth, ImU32 color) {
    ImFont* f = ImGui::GetFont();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float w = std::min(maxWidth, textWidth(f, text));
    const bool cut = drawTextFit(ImGui::GetWindowDrawList(), f, p, maxWidth, color, text);
    ImGui::Dummy(ImVec2(std::max(1.0f, w), f->FontSize));
    if (cut && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) tooltip(text);
}

void title(const char* text) {
    ImGui::PushFont(fonts().large);
    ImGui::TextUnformatted(text);
    ImGui::PopFont();
}

void subtitle(const char* text) {
    ImGui::PushFont(fonts().medium);
    ImGui::TextUnformatted(text);
    ImGui::PopFont();
}

void disclosure(const char* id, const char* title, bool* open) {
    ImFont* font = fonts().medium;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float h = S(30), w = ImGui::GetContentRegionAvail().x;
    if (ImGui::InvisibleButton(id, ImVec2(w, h))) *open = !*open;
    const bool hot = ImGui::IsItemHovered();
    if (hot) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 c(p.x + S(6), p.y + h * 0.5f);
    const float a = S(4), b = S(2);
    const ImVec2 right[3] = {{c.x - b, c.y - a}, {c.x + b, c.y}, {c.x - b, c.y + a}}, down[3] = {{c.x - a, c.y - b}, {c.x, c.y + b}, {c.x + a, c.y - b}};
    dl->AddPolyline(*open ? down : right, 3, hot ? col::kText : col::kTextDim, 0, std::max(1.0f, S(1.6f)));
    drawTextFit(dl, font, ImVec2(p.x + S(20), p.y + (h - font->FontSize) * 0.5f - S(1)), w - S(20), col::kText, title);
}

void hint(const char* text) {
    ImGui::PushFont(fonts().small_);
    ImGui::PushStyleColor(ImGuiCol_Text, toVec4(col::kTextDim));
    ImGui::TextWrapped("%s", text);
    ImGui::PopStyleColor();
    ImGui::PopFont();
}

// ---------------------------------------------------------------------------
// Botões
// ---------------------------------------------------------------------------
namespace {

struct ButtonColors { ImU32 base, hover, press, border, ink; };

ButtonColors colorsFor(ButtonStyle st) {
    switch (st) {
        case ButtonStyle::Primary: return {col::kAccent, col::kAccentHover, col::kAccentDim, 0, IM_COL32_WHITE};
        case ButtonStyle::Danger:  return {IM_COL32(184, 52, 58, 255), IM_COL32(208, 68, 74, 255), IM_COL32(158, 42, 48, 255), 0, IM_COL32_WHITE};
        case ButtonStyle::Quiet:   return {IM_COL32(255, 255, 255, 0), IM_COL32(255, 255, 255, 22), IM_COL32(255, 255, 255, 38), 0, col::kText};
        case ButtonStyle::Secondary: break;
    }
    return {IM_COL32(255, 255, 255, 6), IM_COL32(255, 255, 255, 24), IM_COL32(255, 255, 255, 40), col::kOutline, col::kText};
}

// Todo botão do app passa por aqui: mesmos estados, cantos e transição.
bool buttonBox(ImGuiID id, const ImRect& bb, const ButtonColors& c, bool on) {
    bool hovered = false, held = false;
    const bool pressed = ImGui::ButtonBehavior(bb, id, &hovered, &held);
    const float t = animate(id, hovered);
    ImU32 bg = mixColor(c.base, c.hover, t);
    if (on) bg = mixColor(col::kSelected, col::kCardHover, t);
    if (held && hovered) bg = c.press;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(bb.Min, bb.Max, ImGui::GetColorU32(bg), S(6));
    if (c.border)
        dl->AddRect(bb.Min, bb.Max, ImGui::GetColorU32(mixColor(c.border, col::kTextDim, t)), S(6));
    ImGui::RenderNavCursor(bb, id);
    if (hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    return pressed;
}

} // namespace

bool button(const char* label, ButtonStyle style, float width, float height, Icon icon, const char* tooltip) {
    ImGuiWindow* win = ImGui::GetCurrentWindow();
    if (win->SkipItems) return false;
    const char* end = labelEnd(label);
    ImFont* font = style == ButtonStyle::Primary ? fonts().medium : fonts().regular;
    const float fs = font->FontSize;
    const float textW = font->CalcTextSizeA(fs, FLT_MAX, 0.0f, label, end).x;
    float glyph = icon == Icon::None ? 0.0f : S(15);
    float gap = glyph > 0.0f ? S(8) : 0.0f;
    if (height <= 0.0f) height = S(34);
    if (width < 0.0f) width = ImGui::GetContentRegionAvail().x;
    if (width == 0.0f) width = textW + glyph + gap + S(24);

    const ImGuiID id = win->GetID(label);
    const ImRect bb(win->DC.CursorPos, ImVec2(win->DC.CursorPos.x + width, win->DC.CursorPos.y + height));
    ImGui::ItemSize(bb, (height - fs) * 0.5f);
    if (!ImGui::ItemAdd(bb, id)) return false;

    const ButtonColors c = colorsFor(style);
    const bool pressed = buttonBox(id, bb, c, false);
    ImDrawList* dl = win->DrawList;
    // Botão estreito: aproxima o ícone do texto e, se ainda não couber, fica só o texto.
    float margin = S(8);
    if (glyph > 0.0f && textW > width - glyph - gap - margin) gap = S(4);
    if (glyph > 0.0f && textW > width - glyph - gap - margin) { glyph = S(12); gap = S(3); margin = S(6); }
    if (glyph > 0.0f && textW > width - glyph - gap - margin) {
        logCut((std::string("sem ícone: ") + label).c_str(), nullptr);
        glyph = gap = 0.0f;
        margin = S(8);
    }
    const float maxText = std::max(0.0f, width - glyph - gap - margin);
    const float x = bb.Min.x + std::max(margin * 0.5f, (width - std::min(textW, maxText) - glyph - gap) * 0.5f);
    const float cy = (bb.Min.y + bb.Max.y) * 0.5f;
    if (glyph > 0.0f) drawIcon(dl, icon, ImVec2(x + glyph * 0.5f, cy), glyph, ImGui::GetColorU32(c.ink));
    drawTextFit(dl, font, ImVec2(x + glyph + gap, cy - fs * 0.5f - S(1)), maxText, c.ink, label, end);
    if (tooltip && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) ui::tooltip(tooltip);
    return pressed;
}

float buttonWidth(const char* label, bool withIcon) {
    ImFont* f = fonts().medium;
    return f->CalcTextSizeA(f->FontSize, FLT_MAX, 0.0f, label, labelEnd(label)).x + S(24) + (withIcon ? S(23) : 0.0f);
}

bool primaryButton(const char* label, float width, float height) { return button(label, ButtonStyle::Primary, width, height); }
bool ghostButton(const char* label, float width, float height)   { return button(label, ButtonStyle::Secondary, width, height); }
bool dangerButton(const char* label, float width, float height)  { return button(label, ButtonStyle::Danger, width, height); }

bool iconButton(const char* idStr, Icon icon, float width, float height, const char* tooltip, bool active) {
    ImGuiWindow* win = ImGui::GetCurrentWindow();
    if (win->SkipItems) return false;
    const ImGuiID id = win->GetID(idStr);
    const ImRect bb(win->DC.CursorPos, ImVec2(win->DC.CursorPos.x + width, win->DC.CursorPos.y + height));
    ImGui::ItemSize(bb);
    if (!ImGui::ItemAdd(bb, id)) return false;
    const bool pressed = buttonBox(id, bb, colorsFor(ButtonStyle::Quiet), active);
    drawIcon(win->DrawList, icon, bb.GetCenter(), std::min(S(16), std::min(width, height) * 0.6f),
             ImGui::GetColorU32(active ? col::kAccentHover : col::kText));
    if (tooltip && tooltip[0] && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) ui::tooltip(tooltip);
    return pressed;
}

bool dropdown(const char* id, const char* const* labels, int count, int* value, float width) {
    ImFont* f = fonts().regular;
    const float h = S(34);
    const ImVec2 p = ImGui::GetCursorScreenPos(), b(p.x + width, p.y + h);
    ImGui::PushID(id);
    if (ImGui::InvisibleButton("campo", ImVec2(width, h))) ImGui::OpenPopup("opcoes");
    const bool hov = ImGui::IsItemHovered(), open = ImGui::IsPopupOpen("opcoes");
    if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, b, hov ? col::kCardHover : col::kField, S(6));
    dl->AddRect(p, b, open ? col::kAccent : col::kFieldBorder, S(6));
    drawTextFit(dl, f, ImVec2(p.x + S(12), p.y + (h - f->FontSize) * 0.5f - S(1)), width - S(44), col::kText, labels[*value]);
    const ImVec2 c(b.x - S(18), p.y + h * 0.5f);
    const ImVec2 tip[3] = {{c.x - S(4), c.y - S(2)}, {c.x, c.y + S(2)}, {c.x + S(4), c.y - S(2)}};
    dl->AddPolyline(tip, 3, col::kTextDim, 0, std::max(1.0f, S(1.6f)));

    bool changed = false;
    ImGui::SetNextWindowPos(ImVec2(p.x, b.y + S(4)));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(S(6), S(6)));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, S(2)));
    if (ImGui::BeginPopup("opcoes")) {
        for (int i = 0; i < count; ++i) {
            const ImVec2 a = ImGui::GetCursorScreenPos(), e(a.x + width - S(12), a.y + S(32));
            ImGui::PushID(i);
            if (ImGui::InvisibleButton("opcao", ImVec2(e.x - a.x, e.y - a.y))) {
                changed = *value != i;
                *value = i;
                ImGui::CloseCurrentPopup();
            }
            const bool over = ImGui::IsItemHovered();
            ImDrawList* pl = ImGui::GetWindowDrawList();
            if (over || i == *value) pl->AddRectFilled(a, e, over ? col::kCardHover : col::kSelected, S(6));
            drawTextFit(pl, f, ImVec2(a.x + S(10), a.y + (S(32) - f->FontSize) * 0.5f - S(1)), e.x - a.x - S(40), col::kText, labels[i]);
            if (i == *value) drawIcon(pl, Icon::Check, ImVec2(e.x - S(16), a.y + S(16)), S(14), col::kAccentHover);
            if (over) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            ImGui::PopID();
        }
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar(2);
    ImGui::PopID();
    return changed;
}

bool segmented(const char* idStr, const char* const* labels, int count, int* value, float height) {
    if (height <= 0.0f) height = S(34);
    ImFont* f = fonts().regular;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float total = S(6);
    for (int i = 0; i < count; ++i) total += f->CalcTextSizeA(f->FontSize, FLT_MAX, 0, labels[i]).x + S(28);
    dl->AddRectFilled(p, ImVec2(p.x + total, p.y + height), col::kField, S(6));
    dl->AddRect(p, ImVec2(p.x + total, p.y + height), col::kFieldBorder, S(6));
    bool changed = false;
    float x = p.x + S(3);
    ImGui::PushID(idStr);
    for (int i = 0; i < count; ++i) {
        const float tw = f->CalcTextSizeA(f->FontSize, FLT_MAX, 0, labels[i]).x;
        const ImVec2 a(x, p.y + S(3)), b(x + tw + S(28), p.y + height - S(3));
        ImGui::PushID(i);
        ImGui::SetCursorScreenPos(a);
        if (ImGui::InvisibleButton("seg", ImVec2(b.x - a.x, b.y - a.y)) && *value != i) { *value = i; changed = true; }
        const bool hov = ImGui::IsItemHovered();
        const float t = animate(ImGui::GetItemID(), *value == i);
        if (t > 0.0f) dl->AddRectFilled(a, b, mixColor(col::kField, col::kSelected, t), S(5));
        dl->AddText(f, f->FontSize, ImVec2(std::floor(a.x + S(14)), std::floor((a.y + b.y - f->FontSize) * 0.5f - S(1))),
                    (*value == i || hov) ? col::kText : col::kTextDim, labels[i]);
        if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        ImGui::PopID();
        x = b.x;
    }
    ImGui::PopID();
    ImGui::SetCursorScreenPos(p);
    ImGui::Dummy(ImVec2(total, height));
    return changed;
}

// ---------------------------------------------------------------------------
// Campos e painéis
// ---------------------------------------------------------------------------
bool inputText(const char* id, char* buf, size_t bufSize, const char* placeholder,
               float width, ImGuiInputTextFlags flags) {
    ImGui::SetNextItemWidth(width);
    const bool changed = ImGui::InputTextWithHint(id, placeholder, buf, bufSize, flags);
    requireGlyphs(buf);
    fieldBorder();
    return changed;
}

// Contorno do último campo desenhado; azul enquanto está em uso.
void fieldBorder() {
    ImGui::GetWindowDrawList()->AddRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(),
                                        ImGui::IsItemActive() ? col::kAccent : col::kFieldBorder, S(6));
}

bool searchInput(const char* id, char* buf, size_t bufSize, const char* placeholder, float width, bool focus) {
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float h = S(34);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(S(34), (h - ImGui::GetFontSize()) * 0.5f));
    ImGui::SetNextItemWidth(width);
    if (focus) ImGui::SetKeyboardFocusHere();
    ImGui::SetNextItemAllowOverlap();
    bool changed = ImGui::InputTextWithHint(id, placeholder, buf, bufSize);
    requireGlyphs(buf);
    const ImGuiID inputId = ImGui::GetItemID();
    const bool active = ImGui::IsItemActive();
    ImGui::PopStyleVar();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRect(p, ImVec2(p.x + width, p.y + h), active ? col::kAccent : col::kFieldBorder, S(6));
    drawIcon(dl, Icon::Search, ImVec2(p.x + S(18), p.y + h * 0.5f), S(14), col::kTextDim);
    if (buf[0]) {
        ImGui::PushID(id);
        ImGui::SetCursorScreenPos(ImVec2(p.x + width - S(30), p.y + S(4)));
        if (iconButton("limpar", Icon::Close, S(26), S(26), i18n::tr("common.clear_search"))) {
            if (ImGui::GetActiveID() == inputId) ImGui::ClearActiveID();
            buf[0] = '\0';
            changed = true;
        }
        ImGui::PopID();
        ImGui::SetCursorScreenPos(p);
        ImGui::Dummy(ImVec2(width, h));
    }
    return changed;
}

void beginPanel(const char* id, ImVec2 size, float pad, bool autoHeight) {
    ImGui::PushStyleColor(ImGuiCol_ChildBg, toVec4(col::kCard));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(pad, pad));
    ImGui::BeginChild(id, size, ImGuiChildFlags_Borders | (autoHeight ? ImGuiChildFlags_AutoResizeY : 0),
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
}

void endPanel() {
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
}

bool beginDialog(const char* id, float width) {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(width, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(S(24), S(24)));
    const bool open = ImGui::BeginPopupModal(id, nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_AlwaysAutoResize |
                                                              ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    ImGui::PopStyleVar();
    return open;
}

void spinner(float radius, float thickness, ImU32 color) {
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const ImVec2 c(p.x + radius, p.y + radius);
    const float start = std::fmod((float)ImGui::GetTime() * 4.0f, IM_PI * 2.0f);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->PathArcTo(c, radius, start, start + IM_PI * 1.4f, 28);
    dl->PathStroke(color, ImDrawFlags_None, thickness);
    ImGui::Dummy(ImVec2(radius * 2, radius * 2));
}

void progressBar(float fraction, float width, float height) {
    fraction = std::clamp(fraction, 0.0f, 1.0f);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    if (width <= 0.0f) width = ImGui::GetContentRegionAvail().x;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, ImVec2(p.x + width, p.y + height), col::kFieldBorder, height * 0.5f);
    if (fraction > 0.0f)
        dl->AddRectFilled(p, ImVec2(p.x + std::max(height, width * fraction), p.y + height), col::kAccent, height * 0.5f);
    ImGui::Dummy(ImVec2(width, height));
}

float drawPill(ImDrawList* dl, ImVec2 pos, const char* text, ImU32 bg, ImU32 fg, bool alignRight) {
    ImFont* f = fonts().small_;
    const float tw = f->CalcTextSizeA(f->FontSize, FLT_MAX, 0, text).x;
    const float w = tw + S(12), h = S(22);
    if (alignRight) pos.x -= w;
    dl->AddRectFilled(pos, ImVec2(pos.x + w, pos.y + h), bg, S(5));
    dl->AddText(f, f->FontSize, ImVec2(std::floor(pos.x + S(6)), std::floor(pos.y + (h - f->FontSize) * 0.5f - S(0.5f))), fg, text);
    return w;
}

bool emptyState(Icon icon, const char* heading, const char* text, const char* action, Icon actionIcon) {
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const float w = std::min(avail.x, S(460));
    const float left = ImGui::GetCursorPosX() + (avail.x - w) * 0.5f;
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + std::max(0.0f, (avail.y - S(210)) * 0.42f));
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const ImVec2 c(p.x + avail.x * 0.5f, p.y + S(32));
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddCircleFilled(c, S(32), col::kCard, 48);
    drawIcon(dl, icon, c, S(26), col::kTextDim);
    ImGui::Dummy(ImVec2(1, S(72)));

    ImGui::PushFont(fonts().large);
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (avail.x - ImGui::CalcTextSize(heading).x) * 0.5f);
    ImGui::TextUnformatted(heading);
    ImGui::PopFont();

    // Texto centralizado linha a linha.
    ImFont* f = fonts().regular;
    const char* s = text;
    const char* end = text + std::strlen(text);
    if (needsShaping(f, text, end)) {   // ex.: erro com o caminho de um arquivo em chinês
        const float tw = shapedText(f, text, end, w, true).width;
        ImGui::SetCursorPosX(left + (w - tw) * 0.5f);
        textWrapped(text, col::kTextDim, w);
        s = end;
    }
    while (s < end) {
        const char* line = f->CalcWordWrapPositionA(1.0f, s, end, w);
        if (line == s) ++line;
        const float lw = f->CalcTextSizeA(f->FontSize, FLT_MAX, 0, s, line).x;
        ImGui::SetCursorPosX(left + (w - lw) * 0.5f);
        ImGui::PushStyleColor(ImGuiCol_Text, toVec4(col::kTextDim));
        ImGui::TextUnformatted(s, line);
        ImGui::PopStyleColor();
        s = line;
        while (s < end && (*s == ' ' || *s == '\n')) ++s;
    }
    if (!action) return false;
    ImGui::Dummy(ImVec2(1, S(8)));
    const float bw = buttonWidth(action, actionIcon != Icon::None);
    ImGui::SetCursorPosX(left + (w - bw) * 0.5f);
    return button(action, ButtonStyle::Primary, bw, S(36), actionIcon);
}

} // namespace dfiptv::ui
