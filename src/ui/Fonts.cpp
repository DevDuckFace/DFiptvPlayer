#include "ui/Fonts.h"
#include "ui/Args.h"
#include "core/I18n.h"
#include "core/Util.h"
#include "core/Log.h"

#include <imgui_internal.h>

#include <windows.h>
#include <cmath>
#include <cstring>
#include <climits>
#include <initializer_list>
#include <list>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace dfiptv::ui {

namespace {

FontSet g_fonts;

std::string systemFontPath(const char* fileName) {
    wchar_t dir[MAX_PATH]{};
    GetWindowsDirectoryW(dir, MAX_PATH);
    return util::narrow(dir) + "\\Fonts\\" + fileName;
}

// Latin + Latin-1 + Latin Extended-A covers English and Portuguese accents,
// and the punctuation range keeps chat symbols from rendering as boxes.
const ImWchar* glyphRanges() {
    static const ImWchar ranges[] = {
        0x0020, 0x00FF,   // Basic Latin + Latin-1 Supplement
        0x0100, 0x024F,   // Latin Extended-A e B
        0x0370, 0x03FF,   // Grego
        0x0400, 0x04FF,   // Cirílico
        0x1E00, 0x1EFF,   // Latin Extended Additional
        0x2000, 0x206F,   // General punctuation
        0x20A0, 0x20BF,   // Currency symbols
        0x2190, 0x21FF,   // Arrows
        0x2600, 0x26FF,   // Misc symbols
        0,
    };
    return ranges;
}

// Letras digitadas que faltam no atlas (busca, renomear): entram só estas, só no corpo.
std::set<ImWchar> g_typed;
bool g_dirty = false;

// Arquivo de fonte mapeado: o Windows só lê do disco os trechos usados (o de
// chinês passa de 15 MB). Abertos uma vez por montagem do atlas e soltos no fim dela.
class FontFile {
public:
    explicit FontFile(const std::string& path) {
        HANDLE file = CreateFileW(util::widen(path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (file == INVALID_HANDLE_VALUE) return;
        LARGE_INTEGER bytes{};
        HANDLE map = GetFileSizeEx(file, &bytes) && bytes.QuadPart < INT_MAX ? CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr) : nullptr;
        if (map) {
            m_data = MapViewOfFile(map, FILE_MAP_READ, 0, 0, 0);
            CloseHandle(map);
        }
        CloseHandle(file);
        if (m_data) m_size = static_cast<int>(bytes.QuadPart);
    }
    ~FontFile() { if (m_data) UnmapViewOfFile(m_data); }
    FontFile(const FontFile&) = delete;
    FontFile& operator=(const FontFile&) = delete;
    void* data() const { return m_data; }
    int size() const { return m_size; }

private:
    void* m_data = nullptr;
    int m_size = 0;
};
using FileCache = std::map<std::string, FontFile>;

ImFont* addFont(ImGuiIO& io, FileCache& files, const std::string& path, float sizePx, const ImWchar* ranges, bool merge = false) {
    const FontFile& file = files.try_emplace(path, path).first->second;
    if (!file.data()) return nullptr;
    ImFontConfig cfg;
    cfg.OversampleH = 2;
    cfg.OversampleV = 1;
    cfg.PixelSnapH  = true;
    cfg.MergeMode   = merge;
    cfg.FontDataOwnedByAtlas = false;
    return io.Fonts->AddFontFromMemoryTTF(file.data(), file.size(), sizePx, &cfg, ranges);
}

// Fonte do Windows que cobre a letra. A que não existir neste computador é pulada.
const char* fontFileFor(ImWchar c) {
    static const std::string dir = systemFontPath("");
    const auto first = [](std::initializer_list<const char*> names) -> const char* {
        for (const char* n : names) if (util::fileExists(dir + n)) return n;
        return nullptr;
    };
    if ((c >= 0x1100 && c <= 0x11FF) || (c >= 0x3130 && c <= 0x318F) || (c >= 0xAC00 && c <= 0xD7FF)) return first({"malgun.ttf", "gulim.ttc"});
    if ((c >= 0x2E80 && c <= 0x9FFF) || (c >= 0xF900 && c <= 0xFAFF) || (c >= 0xFF00 && c <= 0xFFEF)) return first({"msyh.ttc", "simsun.ttc", "YuGothR.ttc", "msgothic.ttc"});
    if (c >= 0x0900 && c <= 0x0DFF) return first({"Nirmala.ttc", "Nirmala.ttf"});
    if ((c >= 0x0E00 && c <= 0x0EFF) || (c >= 0x1780 && c <= 0x17FF)) return first({"LeelawUI.ttf", "tahoma.ttf"});
    if (c >= 0x1200 && c <= 0x139F) return first({"ebrima.ttf"});
    return first({"segoeui.ttf"});
}

// Junta à última fonte adicionada as letras pedidas, cada uma da fonte do Windows que a tem.
void mergeLetters(ImGuiIO& io, FileCache& files, float sizePx, const std::set<ImWchar>& letters, std::list<ImVector<ImWchar>>& keep) {
    std::map<std::string, ImFontGlyphRangesBuilder> byFile;
    for (const ImWchar c : letters)
        if (const char* f = fontFileFor(c)) byFile[f].AddChar(c);
    for (auto& [file, builder] : byFile) {
        builder.BuildRanges(&keep.emplace_back());
        addFont(io, files, systemFontPath(file.c_str()), sizePx, keep.back().Data, true);
    }
}

std::set<ImWchar> lettersOutsideBase(const std::string& text) {
    std::set<ImWchar> out;
    for (const char *p = text.data(), *end = p + text.size(); p < end;) {
        unsigned int c = 0;
        p += ImTextCharFromUtf8(&c, p, end);
        bool base = c > 0xFFFF;
        for (const ImWchar* r = glyphRanges(); r[0]; r += 2) base |= c >= r[0] && c <= r[1];
        if (!base && c >= 0x20) out.insert(static_cast<ImWchar>(c));
    }
    return out;
}

} // namespace

const std::vector<ChatFontFamily>& chatFontFamilies() {
    static const std::vector<ChatFontFamily> installed = [] {
        static const ChatFontFamily all[] = {
            {"Segoe UI",        "segoeui.ttf",  "segoeuib.ttf"},
            {"Arial",           "arial.ttf",    "arialbd.ttf"},
            {"Verdana",         "verdana.ttf",  "verdanab.ttf"},
            {"Tahoma",          "tahoma.ttf",   "tahomabd.ttf"},
            {"Calibri",         "calibri.ttf",  "calibrib.ttf"},
            {"Trebuchet MS",    "trebuc.ttf",   "trebucbd.ttf"},
            {"Georgia",         "georgia.ttf",  "georgiab.ttf"},
            {"Consolas",        "consola.ttf",  "consolab.ttf"},
            {"Comic Sans MS",   "comic.ttf",    "comicbd.ttf"},
            {"Bahnschrift",     "bahnschrift.ttf", "bahnschrift.ttf"},
        };
        std::vector<ChatFontFamily> out;
        for (const auto& f : all)
            if (util::fileExists(systemFontPath(f.regularFile))) out.push_back(f);
        return out;
    }();
    return installed;
}

FontSet loadFonts(float scale, const ChatFontSpec& chat) {
    ImGuiIO& io = ImGui::GetIO();
    io.Fonts->Clear();

    const std::string regularPath = systemFontPath("segoeui.ttf");
    const std::string mediumPath  = util::fileExists(systemFontPath("seguisb.ttf"))
                                  ? systemFontPath("seguisb.ttf")   // Segoe UI Semibold
                                  : systemFontPath("segoeuib.ttf"); // fall back to Bold
    const std::string boldPath    = systemFontPath("segoeuib.ttf");

    if (scale < 0.6f) scale = 0.6f;
    if (scale > 2.5f) scale = 2.5f;

    FontSet set;
    // Três tamanhos: título (26), corpo (18, com uma variante semibold) e apoio (16).
    // São alturas de linha; a letra tem cerca de 3/4 disso.
    FileCache files;
    std::list<ImVector<ImWchar>> keep;   // o ImGui guarda ponteiros até o Build()
    // Interface em chinês: só as letras que os textos do app usam.
    const std::set<ImWchar> own = lettersOutsideBase(i18n::allText(i18n::language()));
    std::set<ImWchar> body = own;
    body.insert(g_typed.begin(), g_typed.end());
    const auto add = [&](const std::string& path, float px, const std::set<ImWchar>& extra) {
        ImFont* f = addFont(io, files, path, std::round(px * scale), glyphRanges());
        if (f) mergeLetters(io, files, std::round(px * scale), extra, keep);
        return f;
    };
    set.regular = add(regularPath, 18.0f, body);
    set.small_  = add(regularPath, 16.0f, own);
    set.medium  = add(mediumPath,  18.0f, own);
    set.large   = add(mediumPath,  26.0f, own);

    (void)chat;
    (void)boldPath;

    if (!set.regular) {
        LOG_W("Segoe UI not found; falling back to the built-in font");
        ImFont* fallback = io.Fonts->AddFontDefault();
        set = {fallback, fallback, fallback, fallback, fallback, fallback};
    }
    // Any slot that failed to load falls back to the body font.
    if (!set.small_) set.small_ = set.regular;
    if (!set.medium) set.medium = set.regular;
    if (!set.large)  set.large  = set.medium;
    if (!set.huge)   set.huge   = set.large;
    if (!set.chat)   set.chat   = set.small_;

    const ULONGLONG t0 = GetTickCount64();
    io.Fonts->Build();
    if (hasArg(L"--test-perf")) LOG_I("perf: atlas " + std::to_string(io.Fonts->TexWidth) + "x" + std::to_string(io.Fonts->TexHeight) + " em " + std::to_string(GetTickCount64() - t0) + " ms");
    io.Fonts->ClearInputData();   // os arquivos se fecham na saída desta função
    g_dirty = false;
    io.FontDefault = set.regular;

    g_fonts = set;
    return set;
}

const FontSet& fonts() { return g_fonts; }

void requireGlyphs(const char* text) {
    ImFont* f = g_fonts.regular;
    if (!f) return;
    for (const char* end = text + std::strlen(text); text < end;) {
        if (static_cast<unsigned char>(*text) < 0x80) { ++text; continue; }
        unsigned int c = 0;
        text += ImTextCharFromUtf8(&c, text, end);
        const auto w = static_cast<ImWchar>(c);
        if (c > 0xFFFF || f->FindGlyphNoFallback(w)) continue;
        // Já pedida e mesmo assim ausente: nenhuma fonte tem, não insiste.
        if (g_typed.insert(w).second) g_dirty = true;
    }
}

void requestFontReload() { g_dirty = true; }
bool fontsNeedReload() { return g_dirty; }

} // namespace dfiptv::ui
