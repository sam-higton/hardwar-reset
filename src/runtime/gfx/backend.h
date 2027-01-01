#pragma once
// Rendering backend interface.
//
// The DirectDraw and Direct3D 6 objects the game talks to (src/runtime/ddraw, src/runtime/d3d)
// only use this interface. The implementation is Direct3D 11 (d3d11_backend.cpp); another API
// (for example Vulkan) can be added by implementing the same interface.
//
// The renderer need not be inside the game: remote_backend.cpp implements this interface by
// sending every call to the render helper, a 64-bit program that holds the real backend (see
// render_stream.h). record_backend.cpp writes the calls to a file on their way to any backend.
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
//
// The game draws every frame as 3D first and 2D after. With any of the optional picture
// enhancements on (Settings), the backend uses that: the 3D view is drawn on its own, possibly
// larger than the frame, finished (scaled down, shaded, glow, colour) into the frame when the
// first 2D drawing arrives or the frame ends, and the 2D goes over the result untouched.
// The one exception is a small 3D view inside a menu screen (the item a hangar's computer
// shows), which the game draws after that screen's 2D: it is finished on its own rectangle only,
// so the 2D already in the frame stays.
#include <windows.h>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace hw::gfx {

class RayScene;               // gfx/ray_scene.h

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

    // Optional picture enhancements. As shipped all are off and the frame is drawn exactly as without them.
    float supersample = 1.0f;        // the 3D view is drawn this many times larger each way, then scaled down (1 to 2)
    bool smoothTextures = false;     // textures enlarged on screen follow a smooth curve between their pixels (bicubic)
    bool deband = false;             // takes the visible steps out of gradual colour changes
    float sharpen = 0.0f;            // 0 off .. 1 strongest
    float brightness = 1.0f;         // 1 = unchanged; higher lifts the darker parts (0.5 to 2)
    float contrast = 1.0f;           // 1 = unchanged (0.5 to 1.5)
    float saturation = 1.0f;         // 1 = unchanged, 0 = grey (0 to 2)
    float bloom = 0.0f;              // glow around bright things: 0 off .. 1 strongest
    float ambientOcclusion = 0.0f;   // shading where surfaces meet: 0 off .. 1 strongest
    // How the game projects its view (see patches.cpp), for placing pixels in space from the depth buffer.
    float fov = 1.0f;                // the factor its view scale is divided by
    bool widescreenFix = true;       // its horizontal view scale is corrected for the frame's shape
    int pictureView = 0;             // [debug] picture_view: 1 = the occlusion alone, 2 = the glow alone, in place of the 3D view

    // Lighting. Ray traced needs the render helper's Vulkan renderer, a graphics card with ray
    // tracing and the scene read out of the game (src/runtime/scene); without any of these the
    // picture is the game's own. (Added at the end: recordings made before these existed still play.)
    int lighting = 0;                // 0 = the game's own shading; 1 = ray traced: the renderer lights the scene itself
    int lightingView = 0;            // [debug] lighting_view: one step of the ray-traced picture alone (gfx::RayShow)
    int lightingRays = 0;            // rays through each pixel of the ray-traced picture: 1, 2 or 4 (smoother edges); 0 = as the quality level says
    int shadowRays = -1;             // rays per pixel toward the sun (0 = no shadows, 1 = hard edged); -1 = as the quality level says
    int skyRays = -1;                // rays per pixel into the sky (0 = the sky's light reaches everywhere); -1 = as the quality level says
    float exposure = 0.0f;           // 0 = follows how bright the view is; else a fixed factor
    // (Added later again: recordings from before these still play, at the quality level "high".)
    int lightingQuality = 2;         // 0 low: light that arrives directly only; 1 medium, 2 high, 3 ultra: bounced light and reflections too
    // For looking into it (replays' --opt): each -1 = as the quality level says.
    int bounceRays = -1;             // rays per pixel for light that arrives by way of another surface (0 = none)
    int mirrorRays = -1;             // for reflections (0 = none)
    int bounceDivide = -1;           // their picture is this many times smaller each way than the screen's
    int smoothPasses = -1;           // how often it is smoothed across
    // The air of the ray-traced picture. (Added later again: recordings from before these play
    // with the game's own clouds and haze.)
    int clouds = 0;                  // 0 = the game's own flat layers; 1 = a volume in their place; 2 = none; 3 = as the game's own option says, a volume where it has them on
    int haze = 0;                    // 0 = the game's own, by distance; 1 = that, and air that catches the sun's and the lamps' light
    int cloudSteps = -1;             // samples through the clouds along each pixel's ray; -1 = as the quality level says
    int hazeSteps = -1;              // and through the air up to what the pixel shows
    float viewPitch = 0.0f;          // for looking at the sky in a replay (--opt view_pitch): the ray-traced picture's eye tilted up by this many degrees; what the game draws itself stays where it was
};
const size_t kSettingsBytesBeforeLighting = offsetof(Settings, lighting);   // what a recording from before the lighting settings holds
const size_t kSettingsBytesBeforeQuality = offsetof(Settings, lightingQuality);   // and one from before the quality levels
const size_t kSettingsBytesBeforeAir = offsetof(Settings, clouds);   // and one from before volumetric clouds and haze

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

    // The name of the capture about to be read with ReadFrame. Only a recording keeps it.
    virtual void Label(const char* text) { (void)text; }

    // Something about the scene the triangles come from (gfx/scene_records.h): models, where
    // they stand, the camera, which triangles belong to which model. Sent in the order things
    // happen, between the draws. A renderer that only shows the game's own triangles ignores it.
    virtual void Scene(uint16_t kind, const void* data, uint32_t bytes) {
        (void)kind;
        (void)data;
        (void)bytes;
    }

    // The way to trace rays through the captured scene, where this renderer can (gfx/ray_scene.h).
    virtual RayScene* Rays() { return nullptr; }

    // Changes when the renderer was replaced while running and every texture handed over so far
    // is gone: whoever holds texture ids then forgets them (without DestroyTexture) and creates
    // and fills its textures again.
    virtual unsigned Generation() const { return 0; }
};

const uint32_t kOverlayUntouched = 0xFF000000u;   // value the overlay buffer is filled with; the game writes top byte 00

Backend* CreateD3D11Backend();

// In the game only. The backend named ("d3d11" or "vulkan") runs in the render helper; Init
// starts it and is false when it cannot be had.
Backend* CreateRemoteBackend(const wchar_t* helperBackend);
// In the game only. Writes every call to `file` (at most `maxFrames` frames of them, 0 = all)
// and passes it on to `inner`, which it owns and which has been started with Init for this
// window and these settings.
Backend* CreateRecordingBackend(Backend* inner, const wchar_t* file, int maxFrames, HWND window, const Settings& settings);

}  // namespace hw::gfx
