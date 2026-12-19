#pragma once

namespace dfiptv::player {

// A borderless child window layered over the application's OpenGL surface.
// Video backends render into it, so the picture appears inside the UI instead
// of in a separate top-level window.
class VideoSurface {
public:
    VideoSurface() = default;
    ~VideoSurface();

    VideoSurface(const VideoSurface&)            = delete;
    VideoSurface& operator=(const VideoSurface&) = delete;

    // `parentHwnd` is the main window handle.
    bool create(void* parentHwnd);
    void destroy();

    void* handle() const { return m_hwnd; }
    bool  valid()  const { return m_hwnd != nullptr; }

    // Position in pixels, relative to the parent's client area.
    void setBounds(int x, int y, int width, int height);
    void setVisible(bool visible);
    bool visible() const { return m_visible; }

    // Repaints the black backdrop, used when playback stops.
    void clear();

    // Punches a hole in the video window, in coordinates local to it.
    //
    // The surface is a native child window sitting on top of the OpenGL
    // canvas, so anything the UI draws over it is hidden. Excluding a
    // rectangle lets a menu or overlay show through without resizing the
    // video. Pass a zero-sized rectangle to restore the full surface.
    // A second, independent hole can be passed (the live info banner at the
    // top while the control bar sits at the bottom).
    void setClipExclusion(int x, int y, int width, int height,
                          int x2 = 0, int y2 = 0, int width2 = 0, int height2 = 0);

private:
    void* m_parent  = nullptr;
    void* m_hwnd    = nullptr;
    bool  m_visible = false;

    // Last applied exclusion, so the region is only rebuilt when it changes.
    int   m_clipX = 0, m_clipY = 0, m_clipW = 0, m_clipH = 0;
    int   m_clip2X = 0, m_clip2Y = 0, m_clip2W = 0, m_clip2H = 0;
    int   m_lastX = 0, m_lastY = 0, m_lastWidth = 0, m_lastHeight = 0;
};

} // namespace dfiptv::player
