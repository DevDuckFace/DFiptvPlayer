#pragma once
// Base visual do app: cores, escala, texto e os controles usados por todas as telas.
//
// Regras: espaços 4/8/12/16/24; cantos 6 (controles) e 10 (cards); três textos
// (título, corpo, apoio); azul só na ação principal e no item ativo. Medidas são
// lógicas: passe sempre por S(), que aplica a escala do Windows.

#include <imgui.h>

namespace dfiptv::ui {

namespace col {
inline constexpr ImU32 kAccent      = IM_COL32( 47, 128, 237, 255);  // #2F80ED
inline constexpr ImU32 kAccentHover = IM_COL32( 74, 147, 240, 255);  // #4A93F0
inline constexpr ImU32 kAccentDim   = IM_COL32( 31, 111, 217, 255);  // #1F6FD9
inline constexpr ImU32 kLive        = IM_COL32(233,  72,  72, 255);
inline constexpr ImU32 kOk          = IM_COL32( 72, 199, 132, 255);
inline constexpr ImU32 kWarn        = IM_COL32(236, 178,  74, 255);
inline constexpr ImU32 kError       = IM_COL32(255, 128, 128, 255);
inline constexpr ImU32 kBg          = IM_COL32( 14,  17,  23, 255);  // #0E1117
inline constexpr ImU32 kPanel       = IM_COL32( 21,  26,  35, 255);  // #151A23
inline constexpr ImU32 kCard        = IM_COL32( 28,  35,  48, 255);  // #1C2330
inline constexpr ImU32 kCardHover   = IM_COL32( 38,  49,  70, 255);  // #263146
inline constexpr ImU32 kField       = IM_COL32( 17,  22,  30, 255);  // campos: mais escuros que os painéis
inline constexpr ImU32 kFieldBorder = IM_COL32( 74,  88, 114, 255);  // contorno dos campos e trilhas
inline constexpr ImU32 kSelected    = IM_COL32( 38,  58,  92, 255);  // item ativo
inline constexpr ImU32 kRing        = IM_COL32(255,  36,  36, 255);  // contorno do canal selecionado na Grade
inline constexpr ImU32 kThumb       = IM_COL32( 52,  62,  82, 255);  // fundo neutro das miniaturas
inline constexpr ImU32 kBorder      = IM_COL32( 42,  52,  70, 255);  // #2A3446
inline constexpr ImU32 kOutline     = IM_COL32( 92, 106, 132, 255);  // contorno do botão secundário
inline constexpr ImU32 kTextDim     = IM_COL32(169, 180, 198, 255);  // #A9B4C6
inline constexpr ImU32 kText        = IM_COL32(255, 255, 255, 255);
} // namespace col

// Aplica cores e medidas para a escala dada (1.0 = 100%, 1.25 = 125%...).
void  applyTheme(float scale = 1.0f);
float S(float logical);     // medida lógica -> pixels
float uiScale();

ImU32 mixColor(ImU32 a, ImU32 b, float t);
// Transição 0..1 guardada por id na janela atual.
float animate(ImGuiID id, bool on, float ms = 120.0f);

// Ícones vetoriais (a fonte do sistema não traz esses símbolos).
enum class Icon {
    None,
    Search,      // lupa
    More,        // três pontos
    Check,
    Plus,
    List,        // linhas com marcador (playlists)
    Radio,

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
    Captions,       // legendas ligadas: quadro cheio
    CaptionsOff,    // desligadas: só o contorno
};

// `size` é a largura total; desenhado centrado em `center`.
void drawIcon(ImDrawList* dl, Icon icon, ImVec2 center, float size, ImU32 color);

// --- texto -------------------------------------------------------------------
void title(const char* text);       // título da tela
void subtitle(const char* text);    // título de grupo ou card
void hint(const char* text);        // texto de apoio
void disclosure(const char* id, const char* title, bool* open);   // título de um grupo que abre e fecha
// Largura em pixels de um texto qualquer, em qualquer escrita (ver ScriptText.h).
float textWidth(ImFont* font, const char* text, const char* end = nullptr);
// Texto com quebra de linha na largura dada (0 = até a borda), em qualquer escrita.
void textWrapped(const char* text, ImU32 color = col::kText, float width = 0.0f);
void tooltip(const char* text);
// Uma linha com reticências; a dica mostra o texto completo quando cortado.
void textEllipsis(const char* text, float maxWidth, ImU32 color = col::kText);
// Igual, direto no draw list. Retorna true se cortou.
bool drawTextFit(ImDrawList* dl, ImFont* font, ImVec2 pos, float maxW, ImU32 color,
                 const char* text, const char* end = nullptr);

// --- botões ------------------------------------------------------------------
enum class ButtonStyle { Secondary, Primary, Danger, Quiet };
// width: 0 = pelo texto, < 0 = toda a largura. height: 0 = padrão (34).
bool button(const char* label, ButtonStyle style = ButtonStyle::Secondary, float width = 0.0f,
            float height = 0.0f, Icon icon = Icon::None, const char* tooltip = nullptr);
float buttonWidth(const char* label, bool withIcon = false);
bool primaryButton(const char* label, float width = 0.0f, float height = 0.0f);
bool ghostButton(const char* label, float width = 0.0f, float height = 0.0f);
bool dangerButton(const char* label, float width = 0.0f, float height = 0.0f);
void fieldBorder();
bool iconButton(const char* id, Icon icon, float width, float height,
                const char* tooltip = nullptr, bool active = false);
// Lista suspensa. Retorna true quando muda.
bool dropdown(const char* id, const char* const* labels, int count, int* value, float width);
// Opções lado a lado (Grade | Abas). Retorna true quando muda.
bool segmented(const char* id, const char* const* labels, int count, int* value, float height = 0.0f);

// --- campos e painéis ----------------------------------------------------------
bool inputText(const char* id, char* buf, size_t bufSize, const char* placeholder,
               float width = -1.0f, ImGuiInputTextFlags flags = 0);
// Busca com lupa e botão de limpar. `focus` leva o cursor para o campo.
bool searchInput(const char* id, char* buf, size_t bufSize, const char* placeholder,
                 float width, bool focus = false);
void beginPanel(const char* id, ImVec2 size, float pad, bool autoHeight = false);
void endPanel();
// Diálogo centralizado (abrir antes com ImGui::OpenPopup(id)); fechar com EndPopup().
bool beginDialog(const char* id, float width);
void spinner(float radius, float thickness, ImU32 color = col::kAccentHover);
void progressBar(float fraction, float width, float height);
// Etiqueta pequena; `alignRight` trata pos.x como a borda direita. Retorna a largura.
float drawPill(ImDrawList* dl, ImVec2 pos, const char* text, ImU32 bg, ImU32 fg, bool alignRight = false);
// Tela vazia com explicação e botão opcional. Retorna true no clique.
bool emptyState(Icon icon, const char* heading, const char* text, const char* action = nullptr,
                Icon actionIcon = Icon::None);

} // namespace dfiptv::ui
