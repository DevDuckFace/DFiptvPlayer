#include "ui/CellOverlay.h"

#include "core/Util.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <windowsx.h>
#include <objidl.h>
#include <gdiplus.h>

#pragma comment(lib, "gdiplus.lib")

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace dfiptv::ui {

namespace {

constexpr wchar_t kClassName[] = L"DFiptvCellOverlay";
constexpr int kBarH = 40;
constexpr UINT_PTR kFadeTimer = 1;
constexpr int kFadeTickMs = 16;
constexpr float kFadeInMs = 150.0f;
constexpr float kFadeOutMs = 400.0f;

// Retângulos dos controles, em pixels da barra.
RECT audioRect(int)    { return RECT{6, 5, 38, 35}; }
RECT sliderRect(int)   { return RECT{44, 14, 144, 26}; }
RECT reloadRect(int w) { return RECT{w - 70, 5, w - 40, 35}; }
RECT closeRect(int w)  { return RECT{w - 36, 5, w - 6, 35}; }
RECT fullRect(int w)   { return RECT{w - 70 - 34, 5, w - 70 - 4, 35}; }

bool inRect(const RECT& r, int x, int y) {
    return x >= r.left && x < r.right && y >= r.top && y < r.bottom;
}

Gdiplus::Color rgba(int a, int r, int g, int b) { return Gdiplus::Color(a, r, g, b); }

} // namespace

struct CellOverlay::Impl {
    CellOverlay* owner = nullptr;          // dono lógico (para os callbacks)
    HWND         hwnd = nullptr;
    HWND         parent = nullptr;         // janela principal
    HDC          mem = nullptr;
    HBITMAP      bmp = nullptr;
    HGDIOBJ      oldBmp = nullptr;
    void*        bits = nullptr;
    int          w = 0, h = 0;
    int          posX = 0, posY = 0;
    State        state;
    State        drawn;                    // o que está desenhado no bitmap
    bool         dirty = true;
    float        alpha = 0.0f;             // 0..255 (fade atual)
    float        target = 0.0f;
    bool         dragging = false;
    unsigned long long lastMove = 0;
    ULONG_PTR    token = 0;
    bool         gdiplus = false;

    Impl() {
        Gdiplus::GdiplusStartupInput in;
        gdiplus = Gdiplus::GdiplusStartup(&token, &in, nullptr) == Gdiplus::Ok;
    }
    ~Impl() {
        if (hwnd) DestroyWindow(hwnd);
        if (mem) {
            SelectObject(mem, oldBmp);
            DeleteDC(mem);
        }
        if (bmp) DeleteObject(bmp);
        if (gdiplus) Gdiplus::GdiplusShutdown(token);
    }

    void ensureBitmap(int width, int height) {
        if (width == w && height == h && mem) return;
        if (mem) {
            SelectObject(mem, oldBmp);
            DeleteDC(mem);
            DeleteObject(bmp);
        }
        w = width;
        h = height;
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = w;
        bi.bmiHeader.biHeight = -h;            // topo para baixo
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        HDC screen = GetDC(nullptr);
        bmp = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        ReleaseDC(nullptr, screen);
        mem = CreateCompatibleDC(nullptr);
        oldBmp = SelectObject(mem, bmp);
        dirty = true;
    }

    // Desenha a barra inteira com GDI+ no bitmap (fundo preto 60%).
    void render() {
        if (!mem || !gdiplus) return;
        Gdiplus::Graphics g(mem);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        g.SetTextRenderingHint(Gdiplus::TextRenderingHintClearTypeGridFit);
        g.Clear(rgba(0, 0, 0, 0));
        Gdiplus::SolidBrush dim(rgba(153, 0, 0, 0));
        g.FillRectangle(&dim, 0, 0, w, h);

        const bool muted = state.muted;
        const Gdiplus::Color accent = rgba(255, 47, 128, 237);   // #2F80ED
        const Gdiplus::Color white = rgba(255, 255, 255, 255);
        const Gdiplus::Color gray = rgba(255, 169, 180, 198);

        // Som: alto-falante; mudo = X vermelho.
        {
            Gdiplus::SolidBrush b(state.selected ? accent : gray);
            Gdiplus::PointF pts[4] = {{12.0f, 15.0f}, {18.0f, 15.0f}, {24.0f, 10.0f}, {24.0f, 26.0f}};
            g.FillPolygon(&b, pts, 4);
            g.FillRectangle(&b, 9.0f, 15.0f, 5.0f, 7.0f);
            if (muted) {
                Gdiplus::Pen p(rgba(255, 230, 80, 80), 2.0f);
                g.DrawLine(&p, 27.0f, 12.0f, 35.0f, 28.0f);
                g.DrawLine(&p, 35.0f, 12.0f, 27.0f, 28.0f);
            }
        }

        // Volume: trilho, parte preenchida e bolinha; número ao lado.
        const RECT sr = sliderRect(w);
        const float frac = std::clamp(static_cast<float>(state.volume) / 200.0f, 0.0f, 1.0f);
        const float knobX = sr.left + frac * (sr.right - sr.left);
        {
            Gdiplus::Pen track(gray, 3.0f);
            g.DrawLine(&track, static_cast<float>(sr.left), 20.0f, static_cast<float>(sr.right), 20.0f);
            Gdiplus::Pen fill(accent, 3.0f);
            g.DrawLine(&fill, static_cast<float>(sr.left), 20.0f, knobX, 20.0f);
            Gdiplus::SolidBrush knob(white);
            g.FillEllipse(&knob, knobX - 5.0f, 15.0f, 10.0f, 10.0f);
        }
        if (w >= 300) {
            Gdiplus::Font font(L"Segoe UI", 8.5f, Gdiplus::FontStyleRegular, Gdiplus::UnitPoint);
            Gdiplus::SolidBrush txt(white);
            Gdiplus::StringFormat fmt;
            fmt.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);
            fmt.SetTrimming(Gdiplus::StringTrimmingEllipsisCharacter);
            const std::wstring vol = std::to_wstring(state.volume);
            g.DrawString(vol.c_str(), -1, &font, Gdiplus::PointF(150.0f, 11.0f), &txt);
            const float nameX = 190.0f;
            const float nameW = static_cast<float>(w) - nameX - 120.0f;
            if (nameW > 30.0f) {
                const std::wstring name = util::widen(state.name);
                g.DrawString(name.c_str(), -1, &font,
                             Gdiplus::RectF(nameX, 10.0f, nameW, 20.0f), &fmt, &txt);
            }
        }

        // Recarregar: seta circular. Fechar: X.
        {
            const RECT rr = reloadRect(w);
            Gdiplus::Pen p(white, 1.8f);
            g.DrawArc(&p, static_cast<float>(rr.left + 5), 12.0f, 16.0f, 16.0f, 40.0f, 280.0f);
            Gdiplus::SolidBrush arrow(white);
            Gdiplus::PointF tri[3] = {
                {static_cast<float>(rr.left + 17), 9.0f},
                {static_cast<float>(rr.left + 22), 14.0f},
                {static_cast<float>(rr.left + 14), 15.0f}};
            g.FillPolygon(&arrow, tri, 3);
            {
                // Tela cheia: quatro cantinhos (para fora = entrar, para dentro = sair).
                const RECT fr = fullRect(w);
                Gdiplus::Pen c(white, 1.8f);
                const float x0 = fr.left + 8.0f, y0 = 11.0f, x1 = fr.left + 22.0f, y1 = 25.0f, k = 5.0f;
                if (!state.fullscreen) {
                    g.DrawLine(&c, x0, y0 + k, x0, y0); g.DrawLine(&c, x0, y0, x0 + k, y0);
                    g.DrawLine(&c, x1 - k, y0, x1, y0); g.DrawLine(&c, x1, y0, x1, y0 + k);
                    g.DrawLine(&c, x0, y1 - k, x0, y1); g.DrawLine(&c, x0, y1, x0 + k, y1);
                    g.DrawLine(&c, x1 - k, y1, x1, y1); g.DrawLine(&c, x1, y1, x1, y1 - k);
                } else {
                    g.DrawLine(&c, x0 + k, y0, x0 + k + 2, y0 + 2); g.DrawLine(&c, x1 - k, y0, x1 - k - 2, y0 + 2);
                    g.DrawLine(&c, x0 + k, y1, x0 + k + 2, y1 - 2); g.DrawLine(&c, x1 - k, y1, x1 - k - 2, y1 - 2);
                }
            }
            const RECT cr = closeRect(w);
            Gdiplus::Pen x(white, 1.8f);
            g.DrawLine(&x, cr.left + 9.0f, 14.0f, cr.left + 21.0f, 26.0f);
            g.DrawLine(&x, cr.left + 21.0f, 14.0f, cr.left + 9.0f, 26.0f);
        }
        // Não há pixel de borda: a barra fica só em preto translúcido.
        drawn = state;
        dirty = false;
    }

    // Empurra o bitmap para a janela com o alpha atual (fade).
    void push() {
        if (!hwnd || !mem) return;
        POINT dst{posX, posY};
        ClientToScreen(parent, &dst);
        SIZE size{w, h};
        POINT src{0, 0};
        BLENDFUNCTION blend{AC_SRC_OVER, 0, static_cast<BYTE>(std::clamp(alpha, 0.0f, 255.0f)), AC_SRC_ALPHA};
        UpdateLayeredWindow(hwnd, nullptr, &dst, &size, mem, &src, 0, &blend, ULW_ALPHA);
    }

    void fadeStep() {
        const float step = 255.0f * kFadeTickMs / (target > alpha ? kFadeInMs : kFadeOutMs);
        if (alpha < target) alpha = std::min(target, alpha + step);
        else if (alpha > target) alpha = std::max(target, alpha - step);
        if (alpha <= 0.0f && target <= 0.0f) {
            ShowWindow(hwnd, SW_HIDE);
            KillTimer(hwnd, kFadeTimer);
            return;
        }
        if (alpha >= target) KillTimer(hwnd, kFadeTimer);
        push();
    }

    void startFade(float to) {
        target = to;
        if (!hwnd) return;
        if (target > 0.0f && !IsWindowVisible(hwnd)) ShowWindow(hwnd, SW_SHOWNOACTIVATE);
        SetTimer(hwnd, kFadeTimer, kFadeTickMs, nullptr);
    }

    void setVolumeFromX(int x) {
        const RECT sr = sliderRect(w);
        const float frac = std::clamp(static_cast<float>(x - sr.left) / static_cast<float>(sr.right - sr.left), 0.0f, 1.0f);
        const int vol = static_cast<int>(std::lround(frac * 200.0f));
        state.volume = vol;
        dirty = true;
        if (owner && owner->m_callback) owner->m_callback(Action::Volume, state.id, vol);
    }
    using Action = CellOverlay::Action;

    LRESULT handle(UINT msg, WPARAM wp, LPARAM lp) {
        switch (msg) {
            case WM_MOUSEMOVE: {
                lastMove = GetTickCount64();
                if (dragging) {
                    setVolumeFromX(GET_X_LPARAM(lp));
                    render();
                    push();
                }
                return 0;
            }
            case WM_LBUTTONDOWN: {
                lastMove = GetTickCount64();
                const int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
                if (inRect(sliderRect(w), x, y) || (inRect(RECT{sliderRect(w).left - 4, 0, sliderRect(w).right + 4, h}, x, y))) {
                    dragging = true;
                    SetCapture(hwnd);
                    setVolumeFromX(x);
                    render();
                    push();
                } else if (inRect(audioRect(w), x, y) && owner && owner->m_callback) {
                    owner->m_callback(Action::Audio, state.id, 0);
                } else if (inRect(fullRect(w), x, y) && owner && owner->m_callback) {
                    owner->m_callback(Action::Fullscreen, state.id, 0);
                } else if (inRect(reloadRect(w), x, y) && owner && owner->m_callback) {
                    owner->m_callback(Action::Reload, state.id, 0);
                } else if (inRect(closeRect(w), x, y) && owner && owner->m_callback) {
                    owner->m_callback(Action::Close, state.id, 0);
                }
                return 0;
            }
            case WM_LBUTTONUP:
                if (dragging) {
                    dragging = false;
                    ReleaseCapture();
                }
                return 0;
            case WM_TIMER:
                if (wp == kFadeTimer) fadeStep();
                return 0;
            case WM_MOUSEACTIVATE:
                return MA_NOACTIVATE;
            default:
                return DefWindowProcW(hwnd, msg, wp, lp);
        }
    }
};

namespace {

LRESULT CALLBACK overlayProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        reinterpret_cast<CellOverlay::Impl*>(cs->lpCreateParams)->hwnd = hwnd;   // antes do retorno de CreateWindowEx
    }
    auto* impl = reinterpret_cast<CellOverlay::Impl*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (impl) return impl->handle(msg, wp, lp);
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void registerClass() {
    static bool done = false;
    if (done) return;
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = overlayProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kClassName;
    RegisterClassExW(&wc);
    done = true;
}

} // namespace

CellOverlay::CellOverlay(void* ownerHwnd) : m_impl(new Impl()) {
    registerClass();
    m_impl->owner = this;
    m_impl->parent = static_cast<HWND>(ownerHwnd);
    m_impl->hwnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, kClassName, L"",
                                   WS_POPUP, 0, 0, 1, 1, nullptr, nullptr,
                                   GetModuleHandleW(nullptr), m_impl);
    if (m_impl->hwnd && m_impl->parent) SetWindowLongPtrW(m_impl->hwnd, GWLP_HWNDPARENT, reinterpret_cast<LONG_PTR>(m_impl->parent));
}

CellOverlay::~CellOverlay() {
    delete m_impl;
}

void CellOverlay::show(const State& state, int clientX, int clientY, int width, int height) {
    if (!m_impl->hwnd || width <= 0) return;
    Impl& im = *m_impl;
    im.ensureBitmap(width, kBarH);
    const bool changed = state.id != im.drawn.id || state.name != im.drawn.name ||
                         state.volume != im.drawn.volume || state.selected != im.drawn.selected ||
                         state.muted != im.drawn.muted;
    im.state = state;
    im.posX = clientX;
    im.posY = clientY + height - kBarH;   // parte de baixo da célula
    if (changed || im.dirty) im.render();
    if (im.target < 255.0f) im.startFade(255.0f);
    im.push();
}

void CellOverlay::hide() {
    m_impl->startFade(0.0f);
}

void CellOverlay::hideNow() {
    Impl& im = *m_impl;
    im.alpha = 0.0f;
    im.target = 0.0f;
    if (im.hwnd) {
        KillTimer(im.hwnd, kFadeTimer);
        ShowWindow(im.hwnd, SW_HIDE);
    }
}

bool CellOverlay::visible() const {
    return m_impl->hwnd && IsWindowVisible(m_impl->hwnd) && m_impl->target > 0.0f;
}

unsigned long long CellOverlay::idleMs() const {
    const unsigned long long now = GetTickCount64();
    return now >= m_impl->lastMove ? now - m_impl->lastMove : 0;
}

} // namespace dfiptv::ui
