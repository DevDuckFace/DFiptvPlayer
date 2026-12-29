#include "ui/ScriptText.h"
#include "ui/Fonts.h"
#include "core/Log.h"
#include "core/Util.h"

#include <imgui_internal.h>

#include <windows.h>
#include <GL/gl.h>
#include <d2d1.h>
#include <dwrite.h>
#include <wrl/client.h>
#pragma comment(lib, "d2d1.lib")
#pragma comment(lib, "dwrite.lib")

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

namespace dfiptv::ui {

namespace {

using Microsoft::WRL::ComPtr;

constexpr std::size_t kMaxCached = 600;
constexpr std::size_t kMaxLines = 40;   // linhas de legenda: a cada palavra entra uma nova
constexpr double      kFrameBudgetMs = 8.0;
// Altura da linha da Segoe UI em relação ao corpo; o ImGui mede fontes pela altura.
constexpr float       kLineToEm = 2048.0f / 2724.0f;

struct Entry {
    ShapedText shaped;
    int        lastFrame = 0;
};
std::unordered_map<std::string, Entry> g_cache;
double g_spentMs = 0.0;

bool rightToLeft(const wchar_t* s, std::size_t n) {   // pela primeira letra
    for (std::size_t i = 0; i < n; ++i) {
        const wchar_t c = s[i];
        if ((c >= 0x0590 && c <= 0x08FF) || (c >= 0xFB1D && c <= 0xFDFF) || (c >= 0xFE70 && c <= 0xFEFC)) return true;
        if (IsCharAlphaW(c)) return false;
    }
    return false;
}

class Renderer {
public:
    static Renderer& get() { static Renderer r; return r; }
    bool ok() const { return m_brush != nullptr; }

    ComPtr<IDWriteTextLayout> layout(const std::wstring& text, ImFont* font, float maxW, bool wrap, ShapedText& out) {
        const bool semi = font == fonts().medium || font == fonts().large;
        return layout(text, L"Segoe UI", semi ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_NORMAL, font->FontSize, font->Ascent, maxW, wrap, out);
    }

    ComPtr<IDWriteTextLayout> layout(const std::wstring& text, const wchar_t* family, DWRITE_FONT_WEIGHT weight, float line, float ascent, float maxW, bool wrap,
                                     ShapedText& out) {
        ComPtr<IDWriteTextFormat> format;
        ComPtr<IDWriteTextLayout> lay;
        if (FAILED(m_write->CreateTextFormat(family, nullptr, weight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, line * kLineToEm, L"", &format)))
            return nullptr;
        if (FAILED(m_write->CreateTextLayout(text.c_str(), static_cast<UINT32>(text.size()), format.Get(), 100000.0f, 100000.0f, &lay)))
            return nullptr;
        // Mesma linha de base do ImGui, qualquer que seja a fonte escolhida.
        lay->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, line, ascent);
        lay->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        DWRITE_TEXT_METRICS m{};
        lay->GetMetrics(&m);
        const float natural = std::ceil(m.widthIncludingTrailingWhitespace);
        out.cut = !wrap && natural > maxW;
        out.width = std::max(1.0f, std::min(natural, std::floor(maxW)));
        if (rightToLeft(text.c_str(), text.size())) {   // lê da direita, mas encosta à esquerda como os outros
            lay->SetReadingDirection(DWRITE_READING_DIRECTION_RIGHT_TO_LEFT);
            lay->SetTextAlignment(wrap ? DWRITE_TEXT_ALIGNMENT_LEADING : DWRITE_TEXT_ALIGNMENT_TRAILING);
        }
        lay->SetMaxWidth(out.width);
        if (wrap) {
            lay->SetWordWrapping(DWRITE_WORD_WRAPPING_EMERGENCY_BREAK);
        } else if (out.cut) {
            const DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
            ComPtr<IDWriteInlineObject> dots;
            m_write->CreateEllipsisTrimmingSign(format.Get(), &dots);
            lay->SetTrimming(&trim, dots.Get());
        }
        lay->GetMetrics(&m);
        out.height = std::max(line, std::ceil(m.height));
        return lay;
    }

    // Desenha em branco no bitmap comum; quem chama copia o que precisa de `alpha`.
    bool raster(IDWriteTextLayout* lay, ShapedText& out, int& w, int& h) {
        out.pad = std::ceil(out.height > 0 ? 6.0f + out.height * 0.15f : 0.0f);
        w = static_cast<int>(out.width + out.pad * 2);
        h = static_cast<int>(out.height + out.pad * 2);
        if (w > 4096 || h > 2048 || !ensureBitmap(w, h)) return false;
        const RECT rc{0, 0, w, h};
        if (FAILED(m_target->BindDC(m_dc, &rc))) return false;
        m_target->BeginDraw();
        m_target->Clear(D2D1::ColorF(0, 0, 0, 0));
        m_target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        m_target->DrawTextLayout(D2D1::Point2F(out.pad, out.pad), lay, m_brush.Get());
        if (FAILED(m_target->EndDraw())) return false;
        GdiFlush();
        return true;
    }
    uint32_t alpha(int x, int y) const { return static_cast<const uint32_t*>(m_bits)[static_cast<std::size_t>(y) * m_w + x] >> 24; }

    bool draw(IDWriteTextLayout* lay, ShapedText& out) {
        int w = 0, h = 0;
        if (!raster(lay, out, w, h)) return false;
        // Texto branco: a cobertura está no alfa; a cor entra na hora de desenhar.
        m_pixels.resize(static_cast<std::size_t>(w) * h);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) m_pixels[static_cast<std::size_t>(y) * w + x] = alpha(x, y) << 24 | 0x00FFFFFFu;
        GLuint id = 0;
        GLint previous = 0;
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &previous);
        glGenTextures(1, &id);
        glBindTexture(GL_TEXTURE_2D, id);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, m_pixels.data());
        glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(previous));
        out.texture = static_cast<ImTextureID>(id);
        out.texSize = ImVec2(static_cast<float>(w), static_cast<float>(h));
        return true;
    }

private:
    Renderer() {
        const D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_SOFTWARE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
        if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(m_write.GetAddressOf()))) ||
            FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, m_d2d.GetAddressOf())) ||
            FAILED(m_d2d->CreateDCRenderTarget(&props, &m_target)) ||
            FAILED(m_target->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &m_brush)))
            LOG_W("DirectWrite indisponível: nomes em outras escritas podem aparecer como '?'");
    }

    bool ensureBitmap(int w, int h) {
        if (w <= m_w && h <= m_h) return true;
        w = std::max({w, m_w, 512});
        h = std::max({h, m_h, 64});
        if (!m_dc) m_dc = CreateCompatibleDC(nullptr);
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = w;
        bi.bmiHeader.biHeight = -h;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        void* bits = nullptr;
        HBITMAP bmp = CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!bmp) return false;
        SelectObject(m_dc, bmp);
        if (m_bitmap) DeleteObject(m_bitmap);
        m_bitmap = bmp;
        m_bits = bits;
        m_w = w;
        m_h = h;
        return true;
    }

    ComPtr<IDWriteFactory>       m_write;
    ComPtr<ID2D1Factory>         m_d2d;
    ComPtr<ID2D1DCRenderTarget>  m_target;
    ComPtr<ID2D1SolidColorBrush> m_brush;
    HDC     m_dc = nullptr;
    HBITMAP m_bitmap = nullptr;
    void*   m_bits = nullptr;
    int     m_w = 0, m_h = 0;
    std::vector<uint32_t> m_pixels;
};

double nowMs() {
    LARGE_INTEGER t, f;
    QueryPerformanceCounter(&t);
    QueryPerformanceFrequency(&f);
    return 1000.0 * static_cast<double>(t.QuadPart) / static_cast<double>(f.QuadPart);
}

} // namespace

bool needsShaping(ImFont* font, const char* text, const char* end) {
    if (!end) end = text + std::strlen(text);
    while (text < end) {
        if (static_cast<unsigned char>(*text) < 0x80) { ++text; continue; }
        unsigned int c = 0;
        text += ImTextCharFromUtf8(&c, text, end);
        // Do hebraico ao mongol as letras se juntam ou mudam de lugar: nunca pelo ImGui,
        // nem se a letra estiver no atlas por ter sido digitada na busca.
        if ((c >= 0x0590 && c < 0x1E00) || c > 0xFFFF || !font->FindGlyphNoFallback(static_cast<ImWchar>(c))) return true;
    }
    return false;
}

const ShapedText& shapedText(ImFont* font, const char* text, const char* end, float maxW, bool wrap) {
    static const ShapedText kNone;
    if (!end) end = text + std::strlen(text);
    maxW = std::clamp(std::floor(maxW), 1.0f, 100000.0f);
    // Sem corte, a largura disponível não muda o desenho: uma entrada só por texto.
    const std::string base = std::string(text, end) + '\x1F' + std::to_string(static_cast<int>(font->FontSize)) +
                             (font == fonts().medium || font == fonts().large ? "b" : "r");
    const int frame = ImGui::GetFrameCount();
    if (!wrap) {
        if (auto it = g_cache.find(base); it != g_cache.end() && it->second.shaped.width <= maxW) {
            it->second.lastFrame = frame;
            return it->second.shaped;
        }
    }
    const std::string cutKey = base + (wrap ? "w" : "c") + std::to_string(static_cast<int>(maxW));
    if (auto it = g_cache.find(cutKey); it != g_cache.end()) {
        it->second.lastFrame = frame;
        return it->second.shaped;
    }

    Renderer& r = Renderer::get();
    if (!r.ok()) return kNone;
    // Sem tempo neste quadro: devolve uma medida aproximada e desenha num dos próximos.
    static ShapedText s_pending;
    s_pending = {};
    s_pending.width = std::min(maxW, font->FontSize * 0.5f * static_cast<float>(ImTextCountCharsFromUtf8(text, end)));
    s_pending.height = font->FontSize;
    if (g_spentMs >= kFrameBudgetMs) return s_pending;

    const double t0 = nowMs();
    ShapedText out;
    const auto lay = r.layout(util::widen(std::string(text, end)), font, maxW, wrap, out);
    const bool drawn = lay && r.draw(lay.Get(), out);
    g_spentMs += nowMs() - t0;
    if (!drawn) return s_pending;
    Entry& e = g_cache[wrap || out.cut ? cutKey : base];
    e = {out, frame};
    return e.shaped;
}

namespace {

struct LineEntry {
    CaptionLine line;
    int         lastFrame = 0;
};
std::unordered_map<std::string, LineEntry> g_lines;

ComPtr<IDWriteTextLayout> captionLayout(const CaptionFont& font, const std::string& text, float line, ShapedText& out) {
    Renderer& r = Renderer::get();
    if (!r.ok()) return nullptr;
    const ImFont* f = fonts().medium;
    const DWRITE_FONT_WEIGHT weight = !font.bold ? DWRITE_FONT_WEIGHT_NORMAL
                                    : std::strcmp(font.family, "Segoe UI") == 0 ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_BOLD;
    return r.layout(util::widen(text), util::widen(font.family).c_str(), weight, line, line * f->Ascent / f->FontSize, 100000.0f, false, out);
}

// O contorno: cada ponto fica com a maior cobertura num círculo de raio `r` em volta dele.
std::vector<uint8_t> grown(const std::vector<uint8_t>& ink, int w, int h, int r) {
    std::vector<uint8_t> out(ink.size());
    for (int dy = -r; dy <= r; ++dy) {
        const int reach = static_cast<int>(std::sqrt((r + 0.5f) * (r + 0.5f) - dy * dy));
        for (int dx = -reach; dx <= reach; ++dx) {
            const int x0 = std::max(0, dx), n = w - std::abs(dx);
            for (int y = std::max(0, dy); y < std::min(h, h + dy); ++y) {
                uint8_t* dst = out.data() + static_cast<std::size_t>(y) * w + x0;
                const uint8_t* src = ink.data() + static_cast<std::size_t>(y - dy) * w + x0 - dx;
                for (int i = 0; i < n; ++i) dst[i] = dst[i] > src[i] ? dst[i] : src[i];
            }
        }
    }
    return out;
}

} // namespace

float captionWidth(const CaptionFont& font, float lineHeight, const std::string& text) {
    ShapedText out;
    return captionLayout(font, text, lineHeight, out) ? out.width : 0.0f;
}

const CaptionLine& captionLine(const CaptionFont& font, float lineHeight, const std::string& text) {
    static const CaptionLine kNone;
    const std::string key = text + '\x1F' + font.family + (font.bold ? "b" : "r") + (font.outline ? "o" : "") + std::to_string(static_cast<int>(lineHeight));
    if (auto it = g_lines.find(key); it != g_lines.end()) {
        it->second.lastFrame = ImGui::GetFrameCount();
        return it->second.line;
    }
    if (g_spentMs >= kFrameBudgetMs) return kNone;
    const double t0 = nowMs();
    ShapedText shaped;
    CaptionLine out;
    const auto lay = captionLayout(font, text, lineHeight, shaped);
    if (lay && Renderer::get().raster(lay.Get(), shaped, out.w, out.h)) {
        out.ready = true;
        out.pad = static_cast<int>(shaped.pad);
        out.width = static_cast<int>(shaped.width);
        out.ink.resize(static_cast<std::size_t>(out.w) * out.h);
        for (int y = 0; y < out.h; ++y)
            for (int x = 0; x < out.w; ++x) out.ink[static_cast<std::size_t>(y) * out.w + x] = static_cast<uint8_t>(Renderer::get().alpha(x, y));
        if (font.outline) out.edge = grown(out.ink, out.w, out.h, std::clamp(static_cast<int>(std::lround(lineHeight * 0.055f)), 2, 6));
    }
    g_spentMs += nowMs() - t0;
    if (!out.ready) return kNone;
    LineEntry& e = g_lines[key];
    e = {std::move(out), ImGui::GetFrameCount()};
    return e.line;
}

void drawShaped(ImDrawList* dl, const ShapedText& t, ImVec2 pos, ImU32 color) {
    if (!t.texture) return;
    const ImVec2 a(std::floor(pos.x) - t.pad, std::floor(pos.y) - t.pad);
    dl->AddImage(t.texture, a, ImVec2(a.x + t.texSize.x, a.y + t.texSize.y), ImVec2(0, 0), ImVec2(1, 1), color);
}

void shapedTextNewFrame() {
    g_spentMs = 0.0;
    const int frame = ImGui::GetFrameCount();
    if (g_lines.size() > kMaxLines) std::erase_if(g_lines, [&](const auto& kv) { return frame - kv.second.lastFrame >= 120; });
    if (g_cache.size() <= kMaxCached) return;
    std::erase_if(g_cache, [&](auto& kv) {
        if (frame - kv.second.lastFrame < 120) return false;
        const GLuint id = static_cast<GLuint>(kv.second.shaped.texture);
        glDeleteTextures(1, &id);
        return true;
    });
}

} // namespace dfiptv::ui
