#pragma once
// Turns gfx::Backend calls into commands of the render stream (render_stream.h). Used by the
// remote backend, which sends them to the render helper, and by the recorder, which writes them
// to a file.
#include <algorithm>
#include <cstring>

#include "gfx/render_stream.h"

namespace hw::gfx::stream {

// Where commands go. Begin gives room for one command's payload, which is written in place;
// nullptr means the command cannot be taken (the helper is gone) and is dropped.
class Sink {
public:
    virtual ~Sink() {}
    virtual uint8_t* Begin(Op op, uint32_t payloadBytes, uint32_t answer) = 0;
    virtual void End() = 0;
};

template <class T>
inline bool PutPlain(Sink& s, Op op, const T& body, uint32_t answer = 0) {
    uint8_t* p = s.Begin(op, (uint32_t)sizeof(T), answer);
    if (!p) return false;
    memcpy(p, &body, sizeof(T));
    s.End();
    return true;
}

inline bool PutEmpty(Sink& s, Op op, uint32_t answer = 0) {
    if (!s.Begin(op, 0, answer)) return false;
    s.End();
    return true;
}

inline bool PutInit(Sink& s, HWND window, int clientW, int clientH, const Settings& settings, uint32_t answer) {
    InitCmd c = {};
    c.hwnd = (uint32_t)(UINT_PTR)window;
    c.clientW = clientW;
    c.clientH = clientH;
    c.settingsBytes = (uint32_t)sizeof(Settings);
    c.settings = settings;
    return PutPlain(s, Op::Init, c, answer);
}

inline bool PutFrameSize(Sink& s, int width, int height, uint32_t answer) {
    FrameSizeCmd c = {width, height};
    return PutPlain(s, Op::SetFrameSize, c, answer);
}

inline bool PutTexture(Sink& s, Op op, uint32_t id, int width, int height) {
    TextureCmd c = {id, width, height};
    return PutPlain(s, op, c);
}

// False when the texture is too large for one command (no texture of the game's comes near).
inline bool PutUpdateTexture(Sink& s, uint32_t id, int width, int height, const uint32_t* bgra, int pitchBytes) {
    if (width <= 0 || height <= 0) return false;
    uint64_t bytes = (uint64_t)width * height * 4;
    if (bytes + sizeof(TextureCmd) + sizeof(CmdHeader) > kMaxCommandBytes) return false;
    uint8_t* p = s.Begin(Op::UpdateTexture, (uint32_t)(sizeof(TextureCmd) + bytes), 0);
    if (!p) return false;
    TextureCmd c = {id, width, height};
    memcpy(p, &c, sizeof(c));
    uint8_t* out = p + sizeof(c);
    for (int y = 0; y < height; ++y) memcpy(out + (size_t)y * width * 4, (const uint8_t*)bgra + (size_t)y * pitchBytes, (size_t)width * 4);
    s.End();
    return true;
}

inline bool PutClear(Sink& s, const RECT* rect, bool color, uint32_t argb, bool depth, float z) {
    ClearCmd c = {};
    if (rect) c.rect = *rect;
    c.hasRect = rect ? 1 : 0;
    c.color = color ? 1 : 0;
    c.depth = depth ? 1 : 0;
    c.argb = argb;
    c.z = z;
    return PutPlain(s, Op::Clear, c);
}

inline bool PutSceneBox(Sink& s, const FrameRectF* box) {
    SceneBoxCmd c = {};
    c.has = box ? 1 : 0;
    if (box) c.box = *box;
    return PutPlain(s, Op::SetSceneBox, c);
}

// Batches too large for one command go as several; the pieces break between primitives
// (a multiple of 6 vertices is whole triangles, lines and points alike).
inline bool PutDraw(Sink& s, const DrawState& state, const Vertex* vertices, int count) {
    const int most = (int)((kMaxCommandBytes - sizeof(CmdHeader) - sizeof(DrawCmd)) / sizeof(Vertex)) / 6 * 6;
    while (count > 0) {
        int n = std::min(count, most);
        uint8_t* p = s.Begin(Op::Draw, (uint32_t)(sizeof(DrawCmd) + (size_t)n * sizeof(Vertex)), 0);
        if (!p) return false;
        DrawCmd c = {};
        c.state = state;
        c.count = n;
        memcpy(p, &c, sizeof(c));
        memcpy(p + sizeof(c), vertices, (size_t)n * sizeof(Vertex));
        s.End();
        vertices += n;
        count -= n;
    }
    return true;
}

// The overlay is a buffer of bufW x bufH pixels; only what lies inside the rectangles travels.
inline bool PutOverlay(Sink& s, const uint32_t* pixels, int pitchBytes, int bufW, int bufH, const RECT* rects, int count, const FrameRectF* place) {
    int first = 0;
    while (first < count) {
        // as many rectangles as fit in one command
        uint64_t bytes = sizeof(OverlayCmd);
        int n = 0;
        while (first + n < count) {
            RECT r = rects[first + n];
            r.left = std::clamp<LONG>(r.left, 0, bufW);
            r.right = std::clamp<LONG>(r.right, r.left, bufW);
            r.top = std::clamp<LONG>(r.top, 0, bufH);
            r.bottom = std::clamp<LONG>(r.bottom, r.top, bufH);
            uint64_t more = sizeof(RECT) + (uint64_t)(r.right - r.left) * (r.bottom - r.top) * 4;
            if (n > 0 && bytes + more + sizeof(CmdHeader) > kMaxCommandBytes) break;
            bytes += more;
            ++n;
        }
        if (bytes + sizeof(CmdHeader) > kMaxCommandBytes) return false;   // one rectangle larger than any frame of the game's
        uint8_t* p = s.Begin(Op::Overlay, (uint32_t)bytes, 0);
        if (!p) return false;
        OverlayCmd c = {};
        c.count = n;
        c.hasPlace = place ? 1 : 0;
        if (place) c.place = *place;
        memcpy(p, &c, sizeof(c));
        RECT* outRects = (RECT*)(p + sizeof(c));
        uint8_t* out = p + sizeof(c) + (size_t)n * sizeof(RECT);
        for (int i = 0; i < n; ++i) {
            RECT r = rects[first + i];
            r.left = std::clamp<LONG>(r.left, 0, bufW);
            r.right = std::clamp<LONG>(r.right, r.left, bufW);
            r.top = std::clamp<LONG>(r.top, 0, bufH);
            r.bottom = std::clamp<LONG>(r.bottom, r.top, bufH);
            memcpy(&outRects[i], &r, sizeof(RECT));
            size_t rowBytes = (size_t)(r.right - r.left) * 4;
            for (LONG y = r.top; y < r.bottom; ++y) {
                memcpy(out, (const uint8_t*)pixels + (size_t)y * pitchBytes + (size_t)r.left * 4, rowBytes);
                out += rowBytes;
            }
        }
        s.End();
        first += n;
    }
    return true;
}

inline bool PutReadFrame(Sink& s, uint32_t mapping, uint32_t capacityBytes, uint32_t answer) {
    ReadFrameCmd c = {mapping, capacityBytes};
    return PutPlain(s, Op::ReadFrame, c, answer);
}

inline bool PutWindowSize(Sink& s, int width, int height) {
    WindowSizeCmd c = {width, height};
    return PutPlain(s, Op::WindowSize, c);
}

inline bool PutScene(Sink& s, uint16_t kind, const void* data, uint32_t bytes) {
    if (bytes > kMaxCommandBytes - 64) return false;
    uint8_t* p = s.Begin(Op::Scene, (uint32_t)(sizeof(scene::SceneCmd) + bytes), 0);
    if (!p) return false;
    scene::SceneCmd c = {kind, 0, bytes};
    memcpy(p, &c, sizeof(c));
    if (bytes) memcpy(p + sizeof(c), data, bytes);
    s.End();
    return true;
}

inline bool PutLabel(Sink& s, const char* text) {
    size_t n = strlen(text) + 1;
    uint8_t* p = s.Begin(Op::Label, (uint32_t)n, 0);
    if (!p) return false;
    memcpy(p, text, n);
    s.End();
    return true;
}

}  // namespace hw::gfx::stream
