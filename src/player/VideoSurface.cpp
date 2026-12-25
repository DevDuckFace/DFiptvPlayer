#include "player/VideoSurface.h"
#include "core/Log.h"

#include <windows.h>
#include <algorithm>

namespace dfiptv::player {

namespace {

constexpr const wchar_t* kClassName = L"DFIPTV_VideoSurface";

LRESULT CALLBACK surfaceProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_ERASEBKGND: {
            HDC dc = (HDC)wp;
            RECT rc{};
            GetClientRect(hwnd, &rc);
            HBRUSH brush = CreateSolidBrush(RGB(10, 10, 13));
            FillRect(dc, &rc, brush);
            DeleteObject(brush);
            return 1;
        }
        // Keyboard belongs to the ImGui window, not to the video child.
        case WM_KEYDOWN:
        case WM_KEYUP:
        case WM_SYSKEYDOWN:
        case WM_SYSKEYUP: {
            if (HWND parent = GetParent(hwnd)) return SendMessageW(parent, msg, wp, lp);
            break;
        }
        default: break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void registerClassOnce() {
    static bool registered = false;
    if (registered) return;
    WNDCLASSEXW wc{};
    wc.cbSize        = sizeof(wc);
    wc.lpfnWndProc   = surfaceProc;
    wc.hInstance     = GetModuleHandleW(nullptr);
    wc.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kClassName;
    RegisterClassExW(&wc);
    registered = true;
}

} // namespace

VideoSurface::~VideoSurface() { destroy(); }

bool VideoSurface::create(void* parentHwnd) {
    if (m_hwnd) return true;
    if (!parentHwnd) return false;

    registerClassOnce();
    m_parent = parentHwnd;
    // Born disabled: the picture is drawn by libVLC into a window of its own
    // inside this one, and that window swallowed every click. Windows skips
    // disabled windows (and everything inside them) when deciding who gets mouse
    // input, so clicks go straight to the main window underneath, at the right
    // coordinates. No parent notifications: with many streams open they make
    // creating a window wait on the video threads.
    m_hwnd = CreateWindowExW(WS_EX_NOPARENTNOTIFY, kClassName, L"",
                             WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS | WS_DISABLED,
                             0, 0, 16, 16, (HWND)parentHwnd, nullptr,
                             GetModuleHandleW(nullptr), nullptr);
    if (!m_hwnd) {
        LOG_E("cannot create the video surface window");
        return false;
    }
    return true;
}

void VideoSurface::destroy() {
    if (m_hwnd) {
        DestroyWindow((HWND)m_hwnd);
        m_hwnd = nullptr;
    }
    m_parent  = nullptr;
    m_visible = false;
    m_lastX = m_lastY = m_lastWidth = m_lastHeight = 0;
}

void VideoSurface::setBounds(int x, int y, int width, int height) {
    if (!m_hwnd) return;
    width  = std::max(1, width);
    height = std::max(1, height);

    // Called every frame. Repositioning a window the video output renders into
    // makes it re-validate its swap chain, so skip the call when nothing moved
    // (visibility is handled separately by setVisible).
    if (x == m_lastX && y == m_lastY && width == m_lastWidth && height == m_lastHeight) return;
    m_lastX = x;
    m_lastY = y;
    SetWindowPos((HWND)m_hwnd, HWND_TOP, x, y, width, height,
                 SWP_NOACTIVATE | (m_visible ? SWP_SHOWWINDOW : SWP_HIDEWINDOW));

    // The clip region is expressed in window coordinates, so a resize has to
    // rebuild it or the hole would keep the old geometry.
    if (width != m_lastWidth || height != m_lastHeight) {
        m_lastWidth  = width;
        m_lastHeight = height;
        if ((m_clipW > 0 && m_clipH > 0) || (m_clip2W > 0 && m_clip2H > 0)) {
            int x0 = m_clipX, y0 = m_clipY, w0 = m_clipW, h0 = m_clipH;
            int x1 = m_clip2X, y1 = m_clip2Y, w1 = m_clip2W, h1 = m_clip2H;
            m_clipW = -1;                      // force the rebuild below
            setClipExclusion(x0, y0, w0, h0, x1, y1, w1, h1);
        }
    }
}

void VideoSurface::setClipExclusion(int x, int y, int width, int height,
                                    int x2, int y2, int width2, int height2) {
    if (!m_hwnd) return;

    // Rebuilding a GDI region every frame is wasteful; only react to changes.
    if (x == m_clipX && y == m_clipY && width == m_clipW && height == m_clipH &&
        x2 == m_clip2X && y2 == m_clip2Y && width2 == m_clip2W && height2 == m_clip2H)
        return;
    m_clipX = x;   m_clipY = y;   m_clipW = width;   m_clipH = height;
    m_clip2X = x2; m_clip2Y = y2; m_clip2W = width2; m_clip2H = height2;

    RECT client{};
    GetClientRect((HWND)m_hwnd, &client);
    const int clientW = client.right - client.left;
    const int clientH = client.bottom - client.top;
    if (clientW <= 0 || clientH <= 0) return;

    HRGN   full    = CreateRectRgn(client.left, client.top, client.right, client.bottom);
    double covered = 0.0;
    bool   any     = false;
    // Never let a bad rectangle blank the picture: clamp each hole to the
    // surface and drop them all if together they would swallow most of it.
    auto cut = [&](int hx, int hy, int hw, int hh) {
        if (hw <= 0 || hh <= 0) return;
        const int x0 = std::max(hx, (int)client.left);
        const int y0 = std::max(hy, (int)client.top);
        const int x1 = std::min(hx + hw, (int)client.right);
        const int y1 = std::min(hy + hh, (int)client.bottom);
        if (x1 <= x0 || y1 <= y0) return;
        covered += (double)(x1 - x0) * (y1 - y0) / ((double)clientW * clientH);
        HRGN hole = CreateRectRgn(x0, y0, x1, y1);
        CombineRgn(full, full, hole, RGN_DIFF);
        DeleteObject(hole);
        any = true;
    };
    cut(x, y, width, height);
    cut(x2, y2, width2, height2);

    if (!any || covered > 0.6) {
        DeleteObject(full);
        SetWindowRgn((HWND)m_hwnd, nullptr, TRUE);   // full surface again
        return;
    }
    // SetWindowRgn takes ownership of the region on success.
    SetWindowRgn((HWND)m_hwnd, full, TRUE);
}

void VideoSurface::setVisible(bool visible) {
    if (m_visible == visible) return;
    m_visible = visible;
    if (m_hwnd) ShowWindow((HWND)m_hwnd, visible ? SW_SHOWNOACTIVATE : SW_HIDE);
}

void VideoSurface::clear() {
    if (m_hwnd) InvalidateRect((HWND)m_hwnd, nullptr, TRUE);
}

} // namespace dfiptv::player
