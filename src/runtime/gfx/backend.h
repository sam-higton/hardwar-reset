#pragma once
// Rendering backend interface.
//
// The DirectDraw and Direct3D 6 objects the game talks to (src/runtime/ddraw, src/runtime/d3d)
// only use this interface. The implementation is Direct3D 11 (d3d11_backend.cpp); another API
// (for example Vulkan) can be added by implementing the same interface.
//
// Model: one "frame" that persists between presents. The game addresses it in its own resolution
// (vertex positions, clear rectangles, the overlay); the backend may keep it at a higher one (the
// size it is shown at), so 3D is drawn at the window's real resolution whatever the game's is.
// The game draws into it in two ways, in any order:
//   - 3D: pre-transformed, lit vertices with Direct3D 6 render states (Draw);
//   - 2D: it locks the frame and writes pixels itself (menus, HUD, text). The game never reads
//     the frame back, so those writes are collected in a CPU buffer and laid over the frame
//     (Overlay) without reading anything from the GPU.
// Present shows the frame in the window, keeping its aspect ratio.
#include <windows.h>
#include <cstdint>
#include <vector>

namespace hw::gfx {

typedef uint32_t TextureId;   // 0 = none

// One vertex as the game supplies it: screen-space position, 1/w, colours, one texture coordinate.
struct Vertex {
    float x, y, z, rhw;
    uint32_t diffuse;    // ARGB
    uint32_t specular;   // ARGB; alpha carries the fog factor (255 = no fog)
    float u, v;
};

enum class Topology : uint8_t { Triangles, Lines, Points };

// Everything that selects pipeline state for a batch of primitives. Values are the Direct3D 6
// enumerations unless noted. Compared bytewise (batches are merged when equal), so it has no
// padding holes: keep it that way when adding fields.
struct DrawState {
    TextureId texture = 0;
    uint32_t fogColor = 0;
    uint32_t textureFactor = 0xFFFFFFFF;
    int32_t zBias = 0;
    uint8_t topology = (uint8_t)Topology::Triangles;
    uint8_t zEnable = 1, zWrite = 1, zFunc = 4;                // D3DCMP_LESSEQUAL
    uint8_t blendEnable = 0, srcBlend = 2, dstBlend = 1;       // D3DBLEND_ONE, D3DBLEND_ZERO
    uint8_t cullMode = 1;                                       // D3DCULL_NONE
    uint8_t flatShade = 0;
    uint8_t fogEnable = 0;
    uint8_t specularEnable = 0;
    uint8_t colorOp = 4, colorArg1 = 2, colorArg2 = 0;         // MODULATE, TEXTURE, DIFFUSE
    uint8_t alphaOp = 2, alphaArg1 = 2, alphaArg2 = 0;         // SELECTARG1, TEXTURE, DIFFUSE
    uint8_t alphaTestEnable = 0, alphaFunc = 8, alphaRef = 0;  // D3DCMP_ALWAYS
    uint8_t colorKeyEnable = 0;
    uint8_t minFilter = 2, magFilter = 2, mipFilter = 1;       // D3DTFN_LINEAR, D3DTFG_LINEAR, D3DTFP_NONE
    uint8_t addressU = 1, addressV = 1;                        // D3DTADDRESS_WRAP
    uint8_t pad[2] = {0, 0};
};
static_assert(sizeof(DrawState) == 44, "DrawState must stay free of padding holes");

struct Settings {
    int msaa = 1;             // samples per pixel: 1, 2, 4 or 8
    int anisotropy = 1;       // 1 = as the game asks; 2..16 = anisotropic filtering where the game asks for linear
    bool mipmaps = false;     // build mip levels for the game's textures (it supplies none)
    bool vsync = true;
    bool sharpScaling = false;   // nearest-neighbour when the frame is scaled up by a whole factor
    bool nativeScale = true;     // keep the frame at the size it is shown at (3D at the window's resolution)
    float overlaySharpness = 1.0f;   // scaled 2D drawing: 1 = crisp pixels with smoothed edges, 0 = plain bilinear
    float zBiasUnit = 0.000015f; // depth offset per unit of the game's ZBIAS state
};

// Where the frame ends up inside the window's client area (after aspect-preserving scaling).
struct PresentRect {
    int x = 0, y = 0, w = 0, h = 0;
};

// A rectangle inside the frame, as fractions of its width and height.
struct FrameRectF {
    float x = 0, y = 0, w = 1, h = 1;
};

class Backend {
public:
    virtual ~Backend() {}

    virtual bool Init(HWND window, const Settings& settings) = 0;

    // Sets the game's resolution and (re)creates the frame. Contents start black.
    virtual bool SetFrameSize(int width, int height) = 0;
    virtual int FrameWidth() const = 0;    // the game's resolution
    virtual int FrameHeight() const = 0;
    virtual int RenderWidth() const = 0;   // the resolution the frame is kept at
    virtual int RenderHeight() const = 0;

    // Textures are handed over as 32-bit BGRA.
    virtual TextureId CreateTexture(int width, int height) = 0;
    virtual void UpdateTexture(TextureId id, const uint32_t* bgra, int pitchBytes) = 0;
    virtual void DestroyTexture(TextureId id) = 0;

    // rect == nullptr clears the whole frame. Colour is ARGB.
    virtual void Clear(const RECT* rect, bool color, uint32_t argb, bool depth, float z) = 0;

    // Where the game's whole frame goes inside the kept frame for Clear and Draw (nullptr = all of
    // it, the normal case). With a rectangle, what lies beside it is made black. Used while a menu
    // screen is up over a 3D view, which is then shown in the menus' own shape.
    virtual void SetSceneBox(const FrameRectF* box) = 0;

    // Primitives are already expanded to lists (3 vertices per triangle, 2 per line, 1 per point).
    virtual void Draw(const DrawState& state, const Vertex* vertices, int count) = 0;

    // Lays parts of a CPU buffer of the game's resolution over the frame: within each rectangle,
    // pixels whose top byte is FF (see kOverlayUntouched) are left alone, all others cover the
    // frame. `place` is where the whole buffer goes inside the frame (nullptr = all of it).
    virtual void Overlay(const uint32_t* pixels, int pitchBytes, const RECT* rects, int count, const FrameRectF* place) = 0;

    // Shows the frame in the window. Returns where it was placed.
    virtual PresentRect Present() = 0;

    // Reads the frame as composed (RenderWidth x RenderHeight).
    virtual bool ReadFrame(std::vector<uint32_t>& bgra, int& width, int& height) = 0;

    virtual const char* Name() const = 0;
};

const uint32_t kOverlayUntouched = 0xFF000000u;   // value the overlay buffer is filled with; the game writes top byte 00

Backend* CreateD3D11Backend();

}  // namespace hw::gfx
