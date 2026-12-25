#include "ui/CellOverlay.h"

#include "core/Util.h"

#include "ui/Args.h"

#include <windows.h>
#include <dwmapi.h>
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

// Controles em medidas lógicas (100%): a escala entra no desenho e no clique.
constexpr float kBtn = 32.0f;
struct Box { float x, w; };
Box audioBox()          { return {4, kBtn}; }
Box sliderBox()         { return {44, 92}; }
Box closeBox(float w)   { return {w - 4 - kBtn, kBtn}; }
Box reloadBox(float w)  { return {w - 4 - kBtn * 2, kBtn}; }
Box fullBox(float w)    { return {w - 4 - kBtn * 3, kBtn}; }
bool hasSlider(float w) { return w >= 250; }
bool hit(Box b, float x) { return x >= b.x && x < b.x + b.w; }

Gdiplus::Color rgba(BYTE a, BYTE r, BYTE g, BYTE b) { return Gdiplus::Color(a, r, g, b); }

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
    float        scale = 1.0f;
    int          hover = 0;                // 1 som, 2 tela cheia, 3 recarregar, 4 fechar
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

    // Desenha a barra inteira com GDI+ no bitmap (degradê escuro, sem bordas).
    void render() {
        if (!mem || !gdiplus) return;
        using namespace Gdiplus;
        Graphics g(mem);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
        g.Clear(rgba(0, 0, 0, 0));
        g.ScaleTransform(scale, scale);
        const float W = w / scale, H = static_cast<float>(kBarH), cy = H * 0.5f;
        SolidBrush back(rgba(184, 10, 13, 18));
        g.FillRectangle(&back, 0.0f, 0.0f, W + 1, H + 1);

        const Color accent = rgba(255, 74, 147, 240), white = rgba(255, 255, 255, 255), gray = rgba(255, 190, 199, 214);
        SolidBrush glow(rgba(46, 255, 255, 255));
        auto halo = [&](int which, Box b) {
            if (hover == which) g.FillEllipse(&glow, b.x + 1, cy - 15, 30.0f, 30.0f);
        };

        // Som: alto-falante com ondas; mudo = riscado.
        {
            const Box b = audioBox();
            halo(1, b);
            const Color ink = state.muted ? rgba(255, 255, 128, 128) : state.selected ? accent : gray;
            SolidBrush br(ink);
            Pen pen(ink, 1.7f);
            pen.SetStartCap(LineCapRound); pen.SetEndCap(LineCapRound);
            const float x = b.x + 8;
            const PointF pts[6] = {{x, cy - 3}, {x + 3.5f, cy - 3}, {x + 8, cy - 7}, {x + 8, cy + 7}, {x + 3.5f, cy + 3}, {x, cy + 3}};
            g.FillPolygon(&br, pts, 6);
            if (state.muted || !state.selected) {
                g.DrawLine(&pen, x + 11, cy - 3, x + 17, cy + 3);
                g.DrawLine(&pen, x + 17, cy - 3, x + 11, cy + 3);
            } else {
                g.DrawArc(&pen, x + 6, cy - 4, 7.0f, 8.0f, -55.0f, 110.0f);
                g.DrawArc(&pen, x + 5, cy - 7.5f, 13.0f, 15.0f, -55.0f, 110.0f);
            }
        }

        Font font(L"Segoe UI", 13.0f, FontStyleRegular, UnitPixel);
        SolidBrush txt(white), dim(gray);
        StringFormat fmt(StringFormatFlagsNoWrap);
        fmt.SetTrimming(StringTrimmingEllipsisCharacter);
        fmt.SetLineAlignment(StringAlignmentCenter);

        float nameX = 44;
        if (hasSlider(W)) {
            const Box b = sliderBox();
            const float frac = std::clamp(state.volume / 100.0f, 0.0f, 1.0f), knob = b.x + frac * b.w;
            Pen track(rgba(110, 255, 255, 255), 3.0f), fill(accent, 3.0f);
            track.SetStartCap(LineCapRound); track.SetEndCap(LineCapRound); fill.SetStartCap(LineCapRound);
            g.DrawLine(&track, b.x, cy, b.x + b.w, cy);
            if (knob > b.x + 1) g.DrawLine(&fill, b.x, cy, knob, cy);
            g.FillEllipse(&txt, knob - 5.5f, cy - 5.5f, 11.0f, 11.0f);
            nameX = b.x + b.w + 12;
            if (W >= 330) {
                g.DrawString(std::to_wstring(state.volume).c_str(), -1, &font, RectF(nameX, 0, 34, H), &fmt, &dim);
                nameX += 36;
            }
        }
        const float nameW = fullBox(W).x - 8 - nameX;
        if (nameW > 40)
            g.DrawString(util::widen(state.name).c_str(), -1, &font, RectF(nameX, 0, nameW, H), &fmt, &txt);

        Pen pen(white, 1.7f);
        pen.SetStartCap(LineCapRound); pen.SetEndCap(LineCapRound);
        {   // Tela cheia: cantos para fora (entrar) ou para dentro (sair).
            const Box b = fullBox(W);
            halo(2, b);
            const float mx = b.x + b.w * 0.5f, o = state.fullscreen ? 2.5f : 6.5f, k = state.fullscreen ? 4.0f : -4.0f;
            for (int sx = -1; sx <= 1; sx += 2)
                for (int sy = -1; sy <= 1; sy += 2) {
                    const float px = mx + sx * o, py = cy + sy * o;
                    g.DrawLine(&pen, px, py, px + sx * k, py);
                    g.DrawLine(&pen, px, py, px, py + sy * k);
                }
        }
        {   // Recarregar: seta circular.
            const Box b = reloadBox(W);
            halo(3, b);
            const float mx = b.x + b.w * 0.5f;
            g.DrawArc(&pen, mx - 6.5f, cy - 6.5f, 13.0f, 13.0f, -20.0f, 300.0f);
            const PointF tri[3] = {{mx + 2.0f, cy - 4.2f}, {mx + 8.6f, cy - 8.0f}, {mx + 8.2f, cy - 1.2f}};
            g.FillPolygon(&txt, tri, 3);
        }
        {
            const Box b = closeBox(W);
            halo(4, b);
            const float mx = b.x + b.w * 0.5f;
            g.DrawLine(&pen, mx - 5.5f, cy - 5.5f, mx + 5.5f, cy + 5.5f);
            g.DrawLine(&pen, mx + 5.5f, cy - 5.5f, mx - 5.5f, cy + 5.5f);
        }
        drawn = state;
        dirty = false;
    }

    int controlAt(float x) const {
        const float W = w / scale;
        if (hit(audioBox(), x)) return 1;
        if (hit(fullBox(W), x)) return 2;
        if (hit(reloadBox(W), x)) return 3;
        if (hit(closeBox(W), x)) return 4;
        return 0;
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
        if (alpha == target) KillTimer(hwnd, kFadeTimer);
        push();
    }

    void startFade(float to) {
        target = to;
        if (!hwnd) return;
        if (target > 0.0f && !IsWindowVisible(hwnd)) ShowWindow(hwnd, SW_SHOWNOACTIVATE);
        SetTimer(hwnd, kFadeTimer, kFadeTickMs, nullptr);
    }

    using Action = CellOverlay::Action;

    void setVolumeFromX(float x) {
        const Box b = sliderBox();
        const int vol = static_cast<int>(std::lround(std::clamp((x - b.x) / b.w, 0.0f, 1.0f) * 100.0f));
        state.volume = vol;
        if (owner && owner->m_callback) owner->m_callback(Action::Volume, state.id, vol);
        render();
        push();
    }

    LRESULT handle(UINT msg, WPARAM wp, LPARAM lp) {
        const float x = GET_X_LPARAM(lp) / scale;
        switch (msg) {
            case WM_MOUSEMOVE: {
                lastMove = GetTickCount64();
                TRACKMOUSEEVENT t{sizeof(t), TME_LEAVE, hwnd, 0};
                TrackMouseEvent(&t);
                if (dragging) { setVolumeFromX(x); return 0; }
                if (const int over = controlAt(x); over != hover) { hover = over; render(); push(); }
                SetCursor(LoadCursorW(nullptr, hover ? IDC_HAND : IDC_ARROW));
                return 0;
            }
            case WM_MOUSELEAVE:
                if (hover) { hover = 0; render(); push(); }
                return 0;
            case WM_LBUTTONDOWN: {
                lastMove = GetTickCount64();
                const Box sl = sliderBox();
                if (hasSlider(w / scale) && x >= sl.x - 5 && x <= sl.x + sl.w + 5) {
                    dragging = true;
                    SetCapture(hwnd);
                    setVolumeFromX(x);
                    return 0;
                }
                static constexpr Action kActions[] = {Action::Audio, Action::Fullscreen, Action::Reload, Action::Close};
                const int which = controlAt(x);
                if (which && owner && owner->m_callback) {
                    const std::string id = state.id;   // a ação pode trocar o estado
                    owner->m_callback(kActions[which - 1], id, 0);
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
    if (m_impl->hwnd && hasArg(L"--test-window")) {   // teste: não aparece para o usuário
        BOOL cloak = TRUE;
        DwmSetWindowAttribute(m_impl->hwnd, DWMWA_CLOAK, &cloak, sizeof(cloak));
    }
    if (m_impl->hwnd && m_impl->parent) SetWindowLongPtrW(m_impl->hwnd, GWLP_HWNDPARENT, reinterpret_cast<LONG_PTR>(m_impl->parent));
}

CellOverlay::~CellOverlay() {
    delete m_impl;
}

void CellOverlay::show(const State& state, int clientX, int clientY, int width, int height, float scale) {
    if (!m_impl->hwnd || width <= 0) return;
    Impl& im = *m_impl;
    const int barH = static_cast<int>(std::lround(kBarH * scale));
    if (im.scale != scale) { im.scale = scale; im.dirty = true; }
    im.ensureBitmap(width, barH);
    const bool changed = state.id != im.drawn.id || state.name != im.drawn.name ||
                         state.volume != im.drawn.volume || state.selected != im.drawn.selected ||
                         state.muted != im.drawn.muted || state.fullscreen != im.drawn.fullscreen;
    im.state = state;
    im.posX = clientX;
    im.posY = clientY + height - barH;   // parte de baixo da célula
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
