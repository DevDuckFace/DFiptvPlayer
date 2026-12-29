#include "ui/CaptionCanvas.h"
#include "core/Log.h"

#include <windows.h>
#include <GL/gl.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace dfiptv::ui {

namespace {
constexpr GLenum kBgra = 0x80E1;   // GL_BGRA, que o gl.h do Windows não traz

uint32_t premultiplied(ImU32 c, unsigned a) {
    const auto channel = [&](int shift) { return ((c >> shift & 0xFF) * a + 127) / 255; };
    return a << 24 | channel(IM_COL32_R_SHIFT) << 16 | channel(IM_COL32_G_SHIFT) << 8 | channel(IM_COL32_B_SHIFT);
}
// `src` por cima de `dst`, os dois já multiplicados pelo alfa.
uint32_t over(uint32_t src, uint32_t dst) {
    const uint32_t k = 255 - (src >> 24);
    uint32_t out = 0;
    for (int shift = 0; shift < 32; shift += 8) out |= std::min(255u, (src >> shift & 0xFF) + ((dst >> shift & 0xFF) * k + 127) / 255) << shift;
    return out;
}
} // namespace

void CaptionCanvas::reset(int w, int h, ImU32 fill, float rounding) {
    m_w = std::max(1, w);
    m_h = std::max(1, h);
    const unsigned alpha = fill >> IM_COL32_A_SHIFT;
    m_px.assign(static_cast<std::size_t>(m_w) * m_h, premultiplied(fill, alpha));
    const int r = std::min({static_cast<int>(std::ceil(rounding)), m_w / 2, m_h / 2});
    for (int y = 0; y < r; ++y) {
        for (int x = 0; x < r; ++x) {   // os quatro cantos, com a borda suave
            const float d = std::hypot(rounding - x - 0.5f, rounding - y - 0.5f) - rounding;
            const uint32_t c = premultiplied(fill, static_cast<unsigned>(alpha * std::clamp(0.5f - d, 0.0f, 1.0f)));
            for (const int row : {y, m_h - 1 - y})
                for (const int column : {x, m_w - 1 - x}) m_px[static_cast<std::size_t>(row) * m_w + column] = c;
        }
    }
}

void CaptionCanvas::text(const CaptionLine& line, int x, int y, ImU32 color, float opacity, int top, int bottom) {
    if (!line.ready) return;
    if (!line.edge.empty()) blend(line.edge, line, x, y, IM_COL32_BLACK, opacity, top, bottom);
    blend(line.ink, line, x, y, color, opacity, top, bottom);
}

void CaptionCanvas::blend(const std::vector<uint8_t>& mask, const CaptionLine& line, int x, int y, ImU32 color, float opacity, int top, int bottom) {
    x -= line.pad;
    y -= line.pad;
    const unsigned k = static_cast<unsigned>(std::clamp(opacity, 0.0f, 1.0f) * 255.0f);
    const int y0 = std::max({0, top, y}), y1 = std::min({m_h, bottom, y + line.h}), x0 = std::max(0, x), x1 = std::min(m_w, x + line.w);
    for (int row = y0; row < y1; ++row) {
        const uint8_t* src = mask.data() + static_cast<std::size_t>(row - y) * line.w - x;
        uint32_t* dst = m_px.data() + static_cast<std::size_t>(row) * m_w;
        for (int c = x0; c < x1; ++c)
            if (src[c]) dst[c] = over(premultiplied(color, src[c] * k / 255), dst[c]);
    }
}

void CaptionTexture::upload(const CaptionCanvas& canvas) {
    // O ImGui mistura com alfa simples: desfaz a multiplicação.
    std::vector<uint32_t> px = canvas.pixels();
    for (uint32_t& p : px) {
        const uint32_t a = p >> 24;
        if (a == 0 || a == 255) continue;
        uint32_t out = a << 24;
        for (int shift = 0; shift < 24; shift += 8) out |= std::min(255u, ((p >> shift & 0xFF) * 255 + a / 2) / a) << shift;
        p = out;
    }
    GLint previous = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &previous);
    if (!m_id) glGenTextures(1, &m_id);
    glBindTexture(GL_TEXTURE_2D, m_id);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, canvas.width(), canvas.height(), 0, kBgra, GL_UNSIGNED_BYTE, px.data());
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(previous));
    m_w = canvas.width();
    m_h = canvas.height();
}

void CaptionTexture::draw(ImDrawList* dl, ImVec2 at) const {
    if (m_id) dl->AddImage(static_cast<ImTextureID>(m_id), at, ImVec2(at.x + m_w, at.y + m_h));
}

void CaptionLayer::show(void* parent, const CaptionCanvas& canvas, int x, int y, bool changed) {
    HWND hwnd = static_cast<HWND>(m_hwnd);
    if (!hwnd) {
        static const wchar_t* const kClass = [] {
            WNDCLASSEXW wc{sizeof(wc)};
            wc.lpfnWndProc = DefWindowProcW;
            wc.hInstance = GetModuleHandleW(nullptr);
            wc.lpszClassName = L"DFIPTV_Caption";
            RegisterClassExW(&wc);
            return L"DFIPTV_Caption";
        }();
        hwnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOPARENTNOTIFY, kClass, L"", WS_CHILD | WS_CLIPSIBLINGS | WS_DISABLED,
                               x, y, canvas.width(), canvas.height(), static_cast<HWND>(parent), nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!hwnd) {
            static bool told = false;
            if (!told) LOG_E("a janela da legenda não abriu: " + std::to_string(GetLastError()));
            told = true;
            return;
        }
        m_hwnd = hwnd;
        changed = true;
    }
    if (changed || !m_visible) {
        // O bitmap novo, o tamanho e o lugar entram de uma vez: nada aparece pela metade.
        const HDC dc = CreateCompatibleDC(nullptr);
        BITMAPINFO bi{};
        bi.bmiHeader = {sizeof(BITMAPINFOHEADER), canvas.width(), -canvas.height(), 1, 32, BI_RGB};
        void* bits = nullptr;
        const HBITMAP bitmap = CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (bitmap) {
            std::memcpy(bits, canvas.pixels().data(), canvas.pixels().size() * sizeof(uint32_t));
            const HGDIOBJ old = SelectObject(dc, bitmap);
            POINT at{x, y}, from{};
            SIZE size{canvas.width(), canvas.height()};
            BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
            UpdateLayeredWindow(hwnd, nullptr, &at, &size, dc, &from, 0, &blend, ULW_ALPHA);
            SelectObject(dc, old);
            DeleteObject(bitmap);
        }
        DeleteDC(dc);
    }
    // Ao mudar de lugar, a janela do vídeo volta para a frente: a legenda precisa subir de novo.
    if (!m_visible || x != m_x || y != m_y || GetWindow(hwnd, GW_HWNDPREV))
        SetWindowPos(hwnd, HWND_TOP, x, y, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    m_x = x;
    m_y = y;
    m_visible = true;
}

void CaptionLayer::hide() {
    if (m_visible) ShowWindow(static_cast<HWND>(m_hwnd), SW_HIDE);
    m_visible = false;
}

} // namespace dfiptv::ui
