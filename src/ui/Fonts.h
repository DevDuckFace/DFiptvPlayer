#pragma once
#include <imgui.h>
#include <string>
#include <vector>

namespace dfiptv::ui {

// Loads UI fonts from the system font directory. Segoe UI is present on every
// supported Windows version; if loading fails the ImGui default font is kept.
struct FontSet {
    ImFont* regular = nullptr;   // body text
    ImFont* medium  = nullptr;   // buttons, labels
    ImFont* large   = nullptr;   // page headings
    ImFont* huge    = nullptr;   // login code, hero numbers
    ImFont* small_  = nullptr;   // timestamps, metadata
    ImFont* chat    = nullptr;   // chat messages (family/weight/size from settings)
};

// A typeface the chat can use, by the files Windows ships it as.
struct ChatFontFamily {
    const char* name;          // shown in Settings and stored in the config
    const char* regularFile;   // in %WINDIR%\Fonts
    const char* boldFile;
};
// Families whose regular file is installed on this machine.
const std::vector<ChatFontFamily>& chatFontFamilies();

struct ChatFontSpec {
    std::string family = "Segoe UI";
    bool        bold   = false;
    int         sizePercent = 100;   // of the 13 px base
};

// `scale` multiplies every size (the UI scale setting).
FontSet loadFonts(float scale, const ChatFontSpec& chat = {});

const FontSet& fonts();

// Garante que as letras de um campo de texto existam no atlas (o ImGui desenha o
// campo sozinho). Se faltar alguma, o App refaz as fontes antes do próximo quadro.
void requireGlyphs(const char* text);
void requestFontReload();      // o idioma mudou
bool fontsNeedReload();

} // namespace dfiptv::ui
