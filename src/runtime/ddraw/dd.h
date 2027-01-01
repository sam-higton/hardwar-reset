#pragma once
// Our own DirectDraw 6 and Direct3D 6 objects.
//
// The game creates a DirectDraw object, a few surfaces (the screen, a frame to draw into, a depth
// buffer, textures), a Direct3D device and a viewport, and from then on draws each frame with
// them. None of it reaches Windows' DirectDraw: every call ends in the rendering backend
// (gfx/backend.h). What the game does with these interfaces was recorded with the call tracer
// (trace/); methods the game was never seen to use answer "not implemented" and say so in the log.
#include <windows.h>
#include <ddraw.h>
#include <d3d.h>

#include <cstdint>
#include <vector>

#include "ddraw/iface_stubs.h"
#include "gfx/backend.h"

namespace hw::dd {

class Surface;
class DirectDraw;

// ---- the display: state shared by all objects -------------------------------------------------
struct Display {
    HWND hwnd = nullptr;
    bool exclusive = false;          // the game asked for exclusive fullscreen
    int modeW = 0, modeH = 0;        // the display mode the game set (nothing changes on the real display)
    gfx::Backend* backend = nullptr;
    Surface* frame = nullptr;        // the surface the game composes each frame in
    DirectDraw* ddraw = nullptr;
    bool sceneThisFrame = false;
    unsigned frameNo = 0;
};
extern Display g_display;

// Creates the backend on first use and sizes the frame. False if Direct3D 11 cannot be set up.
bool StartBackend(int frameW, int frameH);
// Shows the finished frame (the game's Flip, or its Blt to the screen).
void PresentFrame();
// Once per frame, when the game sets up its 3D view: decides whether this frame's picture goes in
// the menus' rectangle (a menu screen is up over a 3D view, as in a hangar) and tells the
// renderer. Returns that decision; the view's proportions are then left as the game made them.
// inset: the view is a small one inside the screen (the item a hangar's computer shows), which is
// part of the menu screen and always goes where that goes.
bool SceneInMenuBox(bool inset);

// The CPU buffer the game gets when it locks the frame. See display.cpp.
uint32_t* OverlayPixels();
int OverlayPitch();
void CompositeOverlay();   // lays what the game wrote since the last call over the frame

// True if this machine can run the Direct3D 11 backend (checked before our DirectDraw is handed out).
bool BackendAvailable();

HRESULT CreateDirectDraw(void** out);

// ---- pixel formats ----------------------------------------------------------------------------
void SetDisplayFormat(DDPIXELFORMAT& pf);   // 32-bit X8R8G8B8, what the frame and the screen use
// Converts one row of a surface in the given format to 32-bit BGRA.
void ConvertRowToBGRA(const DDPIXELFORMAT& pf, const void* src, uint32_t* dst, int count, bool keyed, DWORD key);

// ---- surfaces ---------------------------------------------------------------------------------
enum class SurfKind { Primary, Frame, ZBuffer, Texture, Plain };

class Surface final : public IDirectDrawSurface4Stub {
public:
    Surface(SurfKind kind, const DDSURFACEDESC2& desc);

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;

    HRESULT STDMETHODCALLTYPE AddAttachedSurface(LPDIRECTDRAWSURFACE4 s) override;
    HRESULT STDMETHODCALLTYPE Blt(LPRECT dst, LPDIRECTDRAWSURFACE4 src, LPRECT srcRect, DWORD flags, LPDDBLTFX fx) override;
    HRESULT STDMETHODCALLTYPE BltFast(DWORD x, DWORD y, LPDIRECTDRAWSURFACE4 src, LPRECT srcRect, DWORD trans) override;
    HRESULT STDMETHODCALLTYPE DeleteAttachedSurface(DWORD flags, LPDIRECTDRAWSURFACE4 s) override;
    HRESULT STDMETHODCALLTYPE EnumAttachedSurfaces(LPVOID ctx, LPDDENUMSURFACESCALLBACK2 cb) override;
    HRESULT STDMETHODCALLTYPE Flip(LPDIRECTDRAWSURFACE4 target, DWORD flags) override;
    HRESULT STDMETHODCALLTYPE GetAttachedSurface(LPDDSCAPS2 caps, LPDIRECTDRAWSURFACE4* out) override;
    HRESULT STDMETHODCALLTYPE GetBltStatus(DWORD) override { return DD_OK; }
    HRESULT STDMETHODCALLTYPE GetCaps(LPDDSCAPS2 caps) override;
    HRESULT STDMETHODCALLTYPE GetClipper(LPDIRECTDRAWCLIPPER* out) override;
    HRESULT STDMETHODCALLTYPE GetColorKey(DWORD flags, LPDDCOLORKEY key) override;
    HRESULT STDMETHODCALLTYPE GetFlipStatus(DWORD) override { return DD_OK; }
    HRESULT STDMETHODCALLTYPE GetPixelFormat(LPDDPIXELFORMAT pf) override;
    HRESULT STDMETHODCALLTYPE GetSurfaceDesc(LPDDSURFACEDESC2 d) override;
    HRESULT STDMETHODCALLTYPE IsLost() override { return DD_OK; }
    HRESULT STDMETHODCALLTYPE Lock(LPRECT rect, LPDDSURFACEDESC2 d, DWORD flags, HANDLE) override;
    HRESULT STDMETHODCALLTYPE Restore() override { return DD_OK; }
    HRESULT STDMETHODCALLTYPE SetClipper(LPDIRECTDRAWCLIPPER clipper) override;
    HRESULT STDMETHODCALLTYPE SetColorKey(DWORD flags, LPDDCOLORKEY key) override;
    HRESULT STDMETHODCALLTYPE Unlock(LPRECT rect) override;
    HRESULT STDMETHODCALLTYPE GetDDInterface(LPVOID* out) override;
    HRESULT STDMETHODCALLTYPE PageLock(DWORD) override { return DD_OK; }
    HRESULT STDMETHODCALLTYPE PageUnlock(DWORD) override { return DD_OK; }
    HRESULT STDMETHODCALLTYPE GetUniquenessValue(LPDWORD v) override;
    HRESULT STDMETHODCALLTYPE ChangeUniquenessValue() override;

    // The texture this surface is on the GPU, uploaded again if the game changed the pixels. 0 if not a CPU surface.
    gfx::TextureId GpuTexture();
    int Width() const { return (int)desc_.dwWidth; }
    int Height() const { return (int)desc_.dwHeight; }
    SurfKind Kind() const { return kind_; }
    bool Dirty() const { return dirty_; }
    static Surface* FromTexture(LPDIRECT3DTEXTURE2 t);
    LPDIRECT3DTEXTURE2 AsTexture() { return &tex_; }
    void SetBack(Surface* back);       // primary: the back buffer that flips with it

private:
    ~Surface();
    void AllocPixels();
    HRESULT FillRect(const RECT& r, DWORD value);
    HRESULT CopyFrom(const RECT& dr, Surface* src, const RECT& sr, bool keyed);
    RECT FullRect() const { return RECT{0, 0, (LONG)desc_.dwWidth, (LONG)desc_.dwHeight}; }

    // IDirect3DTexture2, reached through QueryInterface on a texture surface.
    struct Tex2 final : IDirect3DTexture2Stub {
        Surface* owner = nullptr;
        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override { return owner->QueryInterface(riid, out); }
        ULONG STDMETHODCALLTYPE AddRef() override { return owner->AddRef(); }
        ULONG STDMETHODCALLTYPE Release() override { return owner->Release(); }
        HRESULT STDMETHODCALLTYPE GetHandle(LPDIRECT3DDEVICE2, LPD3DTEXTUREHANDLE h) override;
        HRESULT STDMETHODCALLTYPE PaletteChanged(DWORD, DWORD) override { return D3D_OK; }
        HRESULT STDMETHODCALLTYPE Load(LPDIRECT3DTEXTURE2 src) override;
    } tex_;

    LONG ref_ = 1;
    SurfKind kind_;
    DDSURFACEDESC2 desc_;
    std::vector<uint8_t> pixels_;     // CPU surfaces (textures, plain off-screen)
    int pitch_ = 0;
    Surface* back_ = nullptr;         // primary -> its back buffer
    Surface* depth_ = nullptr;        // frame -> attached depth buffer
    LPDIRECTDRAWCLIPPER clipper_ = nullptr;
    DDCOLORKEY srcKey_ = {};
    bool hasSrcKey_ = false;
    gfx::TextureId gpuTex_ = 0;
    unsigned gpuGeneration_ = 0;     // the backend's Generation() when gpuTex_ was created
    bool dirty_ = true;
    DWORD uniqueness_ = 1;
    std::vector<uint32_t> convert_;   // scratch for uploads
};

// ---- Direct3D ---------------------------------------------------------------------------------
HRESULT CreateDevice(Surface* target, IDirect3D3* d3d, LPDIRECT3DDEVICE3* out);
HRESULT CreateViewport(LPDIRECT3DVIEWPORT3* out);
HRESULT EnumHalTextureFormats(LPD3DENUMPIXELFORMATSCALLBACK cb, LPVOID ctx);
void FillDeviceDesc(bool hal, bool hw, D3DDEVICEDESC* out);   // respects out->dwSize

}  // namespace hw::dd
