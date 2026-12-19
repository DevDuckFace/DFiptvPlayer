#pragma once
#include <imgui.h>

namespace dfiptv::ui {

// Palette used by every screen. Kept in one place so the look stays coherent.
namespace col {
inline constexpr ImU32 kAccent      = IM_COL32( 47, 128, 237, 255);  // azul #2F80ED
inline constexpr ImU32 kAccentHover = IM_COL32( 74, 147, 240, 255);  // #4A93F0
inline constexpr ImU32 kAccentDim   = IM_COL32( 31, 111, 217, 255);  // ativo #1F6FD9
inline constexpr ImU32 kLive        = IM_COL32(233,  25,  22, 255);  // indicador de ao vivo (vermelho)
inline constexpr ImU32 kOk          = IM_COL32( 60, 190, 120, 255);
inline constexpr ImU32 kWarn        = IM_COL32(230, 170,  60, 255);
inline constexpr ImU32 kError       = IM_COL32(230,  80,  80, 255);
inline constexpr ImU32 kBg          = IM_COL32( 14,  17,  23, 255);  // #0E1117
inline constexpr ImU32 kPanel       = IM_COL32( 21,  26,  35, 255);  // #151A23
inline constexpr ImU32 kCard        = IM_COL32( 28,  35,  48, 255);  // #1C2330
inline constexpr ImU32 kCardHover   = IM_COL32( 38,  49,  70, 255);  // #263146
inline constexpr ImU32 kBorder      = IM_COL32( 42,  52,  70, 255);  // #2A3446
inline constexpr ImU32 kTextDim     = IM_COL32(169, 180, 198, 255);  // #A9B4C6
inline constexpr ImU32 kText        = IM_COL32(255, 255, 255, 255);  // #FFFFFF
} // namespace col

void applyTheme();

// --- small reusable widgets -------------------------------------------------

// Filled accent button. `width` of 0 sizes to the label.
bool primaryButton(const char* label, float width = 0.0f, float height = 0.0f);
bool ghostButton(const char* label, float width = 0.0f, float height = 0.0f);
bool dangerButton(const char* label, float width = 0.0f, float height = 0.0f);

// High-visibility red button with white text outlined in black. Drawn by hand
// because ImGui has no text outline; used where an action must not be missed.
// Push a larger font before calling to scale the label.
bool alertButton(const char* label, float width, float height);

// Square button showing the standard four-corner fullscreen glyph: brackets
// opening inwards to enter, outwards to leave. Drawn rather than typed because
// the bundled fonts have no such symbol.
bool fullscreenButton(const char* id, float width, float height, bool exitIcon);

// --- navigation icons -------------------------------------------------------
// Drawn as vectors rather than glyphs: the bundled system fonts carry no
// symbol set, and ASCII stand-ins looked like punctuation in the sidebar.
enum class Icon {
    Following,   // heart
    Browse,      // compass
    Vods,        // film strip
    Recovery,    // clock with a restore arrow
    Downloads,   // arrow into a tray
    Watching,    // monitor with a play mark
    Settings,    // gear
    Logs,        // lines of text
    About,       // circled i

    // --- player / chrome controls ---
    Menu,           // three bars (sidebar toggle)
    ChevronLeft,
    ChevronRight,
    ChevronUp,
    Play,
    Pause,
    Back5,          // double triangle pointing left
    Forward5,       // double triangle pointing right
    Reload,         // circular arrow
    Stop,           // filled square
    Chat,           // speech bubble
    ChatOff,        // speech bubble struck through
    Theater,        // wide frame with a side column
    Fullscreen,     // four corners pointing out
    FullscreenExit, // four corners pointing in
    Volume,         // speaker with waves
    VolumeMute,     // speaker with a cross
    Send,           // paper plane
    Clear,          // trash can
    Emote,          // smiley face
    Reply,          // curved arrow pointing back
    Close,          // x
    Grid,           // 2x2 squares (multi-player grid)
    Tabs,           // single frame with a tab strip on top
};

// `size` is the icon's full width/height; it is drawn centred on `center`.
void drawIcon(ImDrawList* dl, Icon icon, ImVec2 center, float size, ImU32 color);

// Square-ish button carrying a single vector icon. `active` keeps it lit
// (toggles such as theatre mode); `tooltip` is shown on hover when given.
bool iconButton(const char* id, Icon icon, float width, float height,
                const char* tooltip = nullptr, bool active = false);

enum class ButtonStyle { Ghost, Primary, Danger };

// Icon followed by a text label, for actions that deserve words as well.
bool iconTextButton(const char* label, Icon icon, float width, float height,
                    ButtonStyle style = ButtonStyle::Ghost);

// One tab of the Watch screen's tab strip (one per open stream or VOD).
// The selected tab is solid red with white text so the current one stands out
// at a glance; the others stay neutral and light up on hover. `live` adds a
// pulsing dot, otherwise a small film icon marks a VOD. The close X shows on
// hover and on the selected tab; middle-click closes too.
// Returns true when the tab was clicked; `*closeRequested` is set when the user
// asked to close it.
bool watchTab(const char* id, const char* label, bool selected, bool live,
              bool* closeRequested, float maxWidth = 230.0f);

// Rounded panel that spans the available width; call endCard() to finish.
void beginCard(const char* id, const ImVec2& size, bool* hovered = nullptr);
void endCard();

// Coloured pill, e.g. "LIVE" or a category name.
void badge(const char* text, ImU32 bg, ImU32 fg = IM_COL32_WHITE);

// Section heading with a subtle rule beneath it.
void sectionHeader(const char* text);

// Text truncated with an ellipsis to fit `maxWidth`.
void textEllipsis(const char* text, float maxWidth, ImU32 color = col::kText);

// Grey helper text.
void hint(const char* text);

// Indeterminate spinner drawn at the cursor.
void spinner(float radius = 8.0f, float thickness = 3.0f, ImU32 color = col::kAccent);

// Progress bar with a centred overlay label.
void progressBar(float fraction, const ImVec2& size, const char* overlay);

// Full-width single-line input with a placeholder.
bool inputText(const char* id, char* buf, size_t bufSize, const char* placeholder,
               float width = -1.0f, ImGuiInputTextFlags flags = 0);

// Centres the next item horizontally within the current window.
void centerNextItem(float itemWidth);

} // namespace dfiptv::ui
