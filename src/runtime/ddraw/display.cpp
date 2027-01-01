// The display: backend start-up, the frame's CPU overlay buffer, presenting, frame pacing.
#include <d3d11.h>
#include <mmsystem.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <string>

#include "boot/window.h"
#include "common/png.h"
#include "ddraw/dd.h"
#include "runtime.h"
#include "scene/scene.h"

namespace hw {

HRESULT Unimplemented(const char* iface, const char* method) {
    static std::map<std::string, unsigned> seen;
    unsigned& n = seen[std::string(iface) + "::" + method];
    if (n++ < 2) LOGI("ddraw: the game called %s::%s, which is not implemented", iface, method);
    return DDERR_UNSUPPORTED;
}

}  // namespace hw

namespace hw::dd {

Display g_display;

// ---------------------------------------------------------------------------------------------
// Overlay buffer.
//
// When the game locks the frame it gets this buffer, not the frame itself. The buffer is filled
// with a value the game never writes (top byte FF; the game writes 00RRGGBB). At unlock, whatever
// differs is what the game drew, and only that is laid over the frame. Windows tells us which
// memory pages were written (write watch), so a frame where the game drew a few HUD elements
// costs a few small uploads, not a whole screen, however large the resolution.
//
// The pitch is a multiple of the page size, so every page is one 1024-pixel piece of one row.
// ---------------------------------------------------------------------------------------------
namespace {

const size_t kPage = 4096;
const int kTileW = (int)(kPage / 4);

struct OverlayBuffer {
    uint32_t* pixels = nullptr;
    size_t bytes = 0;
    int w = 0, h = 0, pitch = 0, tilesPerRow = 0;
    bool watched = false;
    std::vector<void*> touched;
    std::vector<RECT> rects;
    std::vector<int> runStart;   // per tile column: first row of the run being collected, or -1
    std::vector<int> runEnd;
} g_ov;

struct Stats {
    DWORD tick = 0;
    unsigned frames = 0, scenes = 0, overlays = 0, rects = 0;
    unsigned long long pixels = 0;
} g_stats;

void Fill32(uint32_t* p, uint32_t v, size_t n) { __stosd((unsigned long*)p, v, n); }

// ---------------------------------------------------------------------------------------------
// Screens without 3D (menus, console, videos, navigation) are 640x400 pictures made for a 4:3
// monitor, which the game stretches over its whole resolution. On a wide screen they are shown in
// a centred rectangle of their own shape instead. [display] menu_aspect: "4:3" (default),
// another ratio such as "16:10", or "stretch" to fill the screen.
//
// In a hangar the menu layer lies over a 3D view. [display] docked_view: "full" (default) draws
// that view over the whole frame, with the menu layer in the rectangle; "box" puts both in the
// rectangle, which is how the game itself would show them on a 4:3 monitor. A small 3D view inside
// a menu screen (the item a hangar's computer shows) belongs to that screen and is always in the
// rectangle with it.
// ---------------------------------------------------------------------------------------------
struct Placement {
    bool inited = false;
    double aspect = 4.0 / 3.0;   // 0 = stretch
    bool boxed = false;          // the last overlay went into the rectangle below
    bool sceneFull = true;       // a 3D view behind a menu fills the frame (docked_view)
    bool sceneBoxed = false;     // this frame's 3D view is drawn into the rectangle too (see SceneInMenuBox)
    bool besideDirty = false;    // a 3D view that filled the frame has left its picture beside the rectangle
    unsigned sceneFrame = ~0u;   // the frame that was decided for
    gfx::FrameRectF rect;
} g_place;

void InitPlacement() {
    if (g_place.inited) return;
    g_place.inited = true;
    std::wstring v = g_rt.ini.GetStr(L"display", L"menu_aspect", L"4:3");
    double a = 0, b = 0;
    if (swscanf_s(v.c_str(), L"%lf:%lf", &a, &b) == 2 && a > 0 && b > 0) g_place.aspect = a / b;
    else g_place.aspect = 0;
    g_place.sceneFull = _wcsicmp(g_rt.ini.GetStr(L"display", L"docked_view", L"full").c_str(), L"box") != 0;
}

// The game's own "a menu is up" variable (see pad.cpp): non-zero on every menu screen and in
// hangars, where the menu layer lies over a 3D view.
bool MenuLayerUp() { return g_rt.knownBuild && *(const int*)0x005219CC != 0; }

// Where the overlay goes for a frame without 3D; false = the whole frame.
bool BoxFor2D(int frameW, int frameH, gfx::FrameRectF& r) {
    InitPlacement();
    if (g_place.aspect <= 0) return false;
    double frame = (double)frameW / frameH;
    if (frame > g_place.aspect * 1.02) {          // wider than the menus: bars left and right
        r.w = (float)(g_place.aspect / frame);
        r.h = 1.0f;
    } else if (frame < g_place.aspect / 1.02) {   // narrower: bars above and below
        r.w = 1.0f;
        r.h = (float)(frame / g_place.aspect);
    } else {
        return false;
    }
    r.x = (1.0f - r.w) / 2;
    r.y = (1.0f - r.h) / 2;
    return true;
}

void FreeOverlay() {
    if (g_ov.pixels) VirtualFree(g_ov.pixels, 0, MEM_RELEASE);
    g_ov = OverlayBuffer();
}

bool AllocOverlay(int w, int h) {
    if (g_ov.pixels && g_ov.w == w && g_ov.h == h) return true;
    FreeOverlay();
    g_ov.w = w;
    g_ov.h = h;
    g_ov.pitch = (int)(((size_t)w * 4 + kPage - 1) & ~(kPage - 1));
    g_ov.tilesPerRow = g_ov.pitch / (int)kPage;
    g_ov.bytes = (size_t)g_ov.pitch * h;
    g_ov.pixels = (uint32_t*)VirtualAlloc(nullptr, g_ov.bytes, MEM_RESERVE | MEM_COMMIT | MEM_WRITE_WATCH, PAGE_READWRITE);
    g_ov.watched = g_ov.pixels != nullptr;
    if (!g_ov.pixels) {
        g_ov.pixels = (uint32_t*)VirtualAlloc(nullptr, g_ov.bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (!g_ov.pixels) {
            LOGE("display: cannot allocate the %dx%d overlay buffer", w, h);
            return false;
        }
        LOGI("display: write watch is not available; the whole overlay is uploaded at every unlock");
    }
    Fill32(g_ov.pixels, gfx::kOverlayUntouched, g_ov.bytes / 4);
    if (g_ov.watched) ResetWriteWatch(g_ov.pixels, g_ov.bytes);
    g_ov.touched.resize(g_ov.bytes / kPage);
    g_ov.runStart.assign(g_ov.tilesPerRow, -1);
    g_ov.runEnd.assign(g_ov.tilesPerRow, -1);
    return true;
}

void EmitRun(int col, int y0, int y1) {
    int x0 = col * kTileW;
    if (x0 >= g_ov.w) return;   // padding beyond the right edge
    RECT r = {x0, y0, std::min(g_ov.w, x0 + kTileW), y1};
    g_ov.rects.push_back(r);
}

}  // namespace

uint32_t* OverlayPixels() { return g_ov.pixels; }
int OverlayPitch() { return g_ov.pitch; }

void CompositeOverlay() {
    gfx::Backend* be = g_display.backend;
    if (!be || !g_ov.pixels) return;
    g_ov.rects.clear();

    if (g_ov.watched) {
        ULONG_PTR count = g_ov.touched.size();
        DWORD granularity = 0;
        if (GetWriteWatch(0, g_ov.pixels, g_ov.bytes, g_ov.touched.data(), &count, &granularity) != 0) return;
        if (count == 0) return;
        // Pages come in ascending order: per tile column, collect runs of consecutive rows.
        const BYTE* base = (const BYTE*)g_ov.pixels;
        for (ULONG_PTR i = 0; i < count; ++i) {
            size_t page = (size_t)((const BYTE*)g_ov.touched[i] - base) / kPage;
            int row = (int)(page / g_ov.tilesPerRow), col = (int)(page % g_ov.tilesPerRow);
            if (g_ov.runStart[col] >= 0 && g_ov.runEnd[col] == row) {
                g_ov.runEnd[col] = row + 1;
            } else {
                if (g_ov.runStart[col] >= 0) EmitRun(col, g_ov.runStart[col], g_ov.runEnd[col]);
                g_ov.runStart[col] = row;
                g_ov.runEnd[col] = row + 1;
            }
        }
        for (int col = 0; col < g_ov.tilesPerRow; ++col) {
            if (g_ov.runStart[col] >= 0) EmitRun(col, g_ov.runStart[col], g_ov.runEnd[col]);
            g_ov.runStart[col] = -1;
        }
        // Join pieces that sit side by side over the same rows (a fully written screen becomes one rectangle).
        std::sort(g_ov.rects.begin(), g_ov.rects.end(), [](const RECT& a, const RECT& b) {
            if (a.top != b.top) return a.top < b.top;
            if (a.bottom != b.bottom) return a.bottom < b.bottom;
            return a.left < b.left;
        });
        size_t out = 0;
        for (size_t i = 0; i < g_ov.rects.size(); ++i) {
            if (out > 0 && g_ov.rects[out - 1].top == g_ov.rects[i].top && g_ov.rects[out - 1].bottom == g_ov.rects[i].bottom &&
                g_ov.rects[out - 1].right == g_ov.rects[i].left)
                g_ov.rects[out - 1].right = g_ov.rects[i].right;
            else
                g_ov.rects[out++] = g_ov.rects[i];
        }
        g_ov.rects.resize(out);
    } else {
        g_ov.rects.push_back(RECT{0, 0, g_ov.w, g_ov.h});
    }
    if (g_ov.rects.empty()) {
        if (g_ov.watched) ResetWriteWatch(g_ov.pixels, g_ov.bytes);
        return;
    }

    // With 3D in the frame, the game's 2D drawing is the HUD and belongs over the whole of it,
    // unless a menu is up (a hangar): the menu layer is laid out like the screens without 3D,
    // which are full-screen pictures: see Placement above.
    gfx::FrameRectF box;
    bool boxed = BoxFor2D(g_ov.w, g_ov.h, box) && (!g_display.sceneThisFrame || g_place.sceneBoxed || MenuLayerUp());
    if (boxed && !g_display.sceneThisFrame && (!g_place.boxed || g_place.besideDirty)) {
        be->Clear(nullptr, true, 0, false, 0.0f);   // whatever was beside the rectangle: the HUD, or a hangar's view
        g_place.besideDirty = false;
    }
    g_place.boxed = boxed;
    g_place.rect = box;
    be->Overlay(g_ov.pixels, g_ov.pitch, g_ov.rects.data(), (int)g_ov.rects.size(), boxed ? &box : nullptr);

    ++g_stats.overlays;
    g_stats.rects += (unsigned)g_ov.rects.size();
    for (const RECT& r : g_ov.rects) {
        g_stats.pixels += (unsigned long long)(r.right - r.left) * (r.bottom - r.top);
        for (LONG y = r.top; y < r.bottom; ++y)
            Fill32((uint32_t*)((BYTE*)g_ov.pixels + (size_t)y * g_ov.pitch) + r.left, gfx::kOverlayUntouched, (size_t)(r.right - r.left));
    }
    if (g_ov.watched) ResetWriteWatch(g_ov.pixels, g_ov.bytes);
}

// ---------------------------------------------------------------------------------------------

// Whether this frame's 3D view goes into the menus' rectangle: only while a menu screen is up, and
// then for a hangar's view when asked for with docked_view=box, and always for a small view inside
// the screen. Such a frame is then the game's 4:3 picture stretched over its resolution, exactly
// like the screens without 3D, and is shown the same way.
bool SceneInMenuBox(bool inset) {
    gfx::Backend* be = g_display.backend;
    if (!be || !g_rt.knownBuild) return false;
    if (g_place.sceneFrame == g_display.frameNo) return g_place.sceneBoxed;
    g_place.sceneFrame = g_display.frameNo;
    InitPlacement();
    gfx::FrameRectF box;
    bool ui = MenuLayerUp() && (inset || !g_place.sceneFull) && BoxFor2D(be->FrameWidth(), be->FrameHeight(), box);
    if (ui != g_place.sceneBoxed) LOGD("display: 3D view %s", ui ? "goes in the menus' rectangle" : "fills the frame");
    g_place.sceneBoxed = ui;
    be->SetSceneBox(ui ? &box : nullptr);
    return ui;
}

bool BackendAvailable() {
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, (UINT)std::size(levels),
                                   D3D11_SDK_VERSION, nullptr, nullptr, nullptr);
    if (FAILED(hr)) LOGE("display: Direct3D 11 is not usable on this machine (%08X)", (unsigned)hr);
    return SUCCEEDED(hr);
}

bool StartBackend(int frameW, int frameH) {
    if (!g_display.hwnd) {
        LOGE("display: the game created its frame before naming a window");
        return false;
    }
    window::Attach(g_display.hwnd);
    window::ApplyLayout(frameW, frameH);
    if (!g_display.backend) {
        gfx::Settings s;
        s.msaa = g_rt.ini.GetInt(L"graphics", L"msaa", 1);
        s.anisotropy = g_rt.ini.GetInt(L"graphics", L"anisotropy", 1);
        s.mipmaps = g_rt.ini.GetBool(L"graphics", L"mipmaps", false);
        s.vsync = g_rt.ini.GetBool(L"display", L"vsync", true);
        s.sharpScaling = g_rt.ini.GetBool(L"display", L"sharp_scaling", false);
        s.nativeScale = g_rt.ini.GetBool(L"graphics", L"native_resolution", true);
        s.overlaySharpness = (float)g_rt.ini.GetFloat(L"display", L"hud_sharpness", 1.0);
        s.zBiasUnit = (float)g_rt.ini.GetFloat(L"graphics", L"zbias_unit", s.zBiasUnit);
        s.supersample = (float)g_rt.ini.GetFloat(L"graphics", L"supersampling", 1.0);
        s.smoothTextures = g_rt.ini.GetBool(L"graphics", L"smooth_textures", false);
        s.deband = g_rt.ini.GetBool(L"graphics", L"deband", false);
        s.sharpen = (float)g_rt.ini.GetFloat(L"graphics", L"sharpen", 0.0);
        s.brightness = (float)g_rt.ini.GetFloat(L"graphics", L"brightness", 1.0);
        s.contrast = (float)g_rt.ini.GetFloat(L"graphics", L"contrast", 1.0);
        s.saturation = (float)g_rt.ini.GetFloat(L"graphics", L"saturation", 1.0);
        s.bloom = (float)g_rt.ini.GetFloat(L"graphics", L"glow", 0.0);
        s.ambientOcclusion = (float)g_rt.ini.GetFloat(L"graphics", L"ambient_occlusion", 0.0);
        s.fov = (float)g_rt.ini.GetFloat(L"display", L"fov", 1.0);
        if (!(s.fov >= 0.5f && s.fov <= 2.0f)) s.fov = 1.0f;   // as patches.cpp reads it
        s.widescreenFix = g_rt.ini.GetBool(L"display", L"widescreen_fix", true);
        s.pictureView = g_rt.ini.GetInt(L"debug", L"picture_view", 0);
        // [graphics] lighting=raytraced: the render helper lights the world anew (scene/capture.cpp reads it out of the game)
        s.lighting = scene::LightingAsked() ? 1 : 0;
        {
            // lighting_quality: low, medium, high or ultra (or 0 to 3)
            const std::wstring q = g_rt.ini.GetStr(L"graphics", L"lighting_quality", L"high");
            s.lightingQuality = !_wcsicmp(q.c_str(), L"low") ? 0 : !_wcsicmp(q.c_str(), L"medium") ? 1 : !_wcsicmp(q.c_str(), L"ultra") ? 3 : 2;
            if (!q.empty() && q[0] >= L'0' && q[0] <= L'3' && q.size() == 1) s.lightingQuality = q[0] - L'0';
        }
        s.lightingRays = g_rt.ini.GetInt(L"graphics", L"lighting_rays", 0);
        s.shadowRays = g_rt.ini.GetInt(L"graphics", L"lighting_shadow_rays", -1);
        s.skyRays = g_rt.ini.GetInt(L"graphics", L"lighting_sky_rays", -1);
        s.exposure = (float)g_rt.ini.GetFloat(L"graphics", L"lighting_exposure", 0.0);
        s.lightingView = g_rt.ini.GetInt(L"debug", L"lighting_view", 0);
        {
            // clouds: game, volumetric or off; haze: game or volumetric (the volumes need ray-traced
            // lighting). A settings file from before the clouds had a choice says nothing: then
            // the game's own "Clouds" option decides whether there are any (see patches.cpp), and
            // where there are, they are volumetric when the lighting is ray traced.
            const std::wstring c = g_rt.ini.GetStr(L"graphics", L"clouds", L""), h = g_rt.ini.GetStr(L"graphics", L"haze", L"volumetric");
            s.clouds = c.empty() ? 3 : !_wcsicmp(c.c_str(), L"volumetric") ? 1 : !_wcsicmp(c.c_str(), L"off") ? 2 : 0;
            s.haze = !_wcsicmp(h.c_str(), L"volumetric") ? 1 : 0;
        }
        // [runtime] renderer: d3d11 = Direct3D 11 inside the game; vulkan = Vulkan in the render
        // helper; d3d11-helper = Direct3D 11 in the render helper (for comparing the two ways).
        std::wstring renderer = g_rt.ini.GetStr(L"runtime", L"renderer", L"d3d11");
        const wchar_t* inHelper = _wcsicmp(renderer.c_str(), L"vulkan") == 0 ? L"vulkan" : _wcsicmp(renderer.c_str(), L"d3d11-helper") == 0 ? L"d3d11" : nullptr;
        gfx::Backend* be = nullptr;
        if (inHelper) {
            be = gfx::CreateRemoteBackend(inHelper);
            if (!be->Init(g_display.hwnd, s)) {
                LOGE("display: the render helper could not be used; the Direct3D 11 renderer inside the game takes over");
                delete be;
                be = nullptr;
            }
        }
        if (!be) {
            be = gfx::CreateD3D11Backend();
            if (!be->Init(g_display.hwnd, s)) {
                delete be;
                return false;
            }
        }
        // [debug] record: every call to the renderer also goes to this file (see render_stream.h)
        std::wstring record = g_rt.ini.GetStr(L"debug", L"record", L"");
        if (!record.empty()) be = gfx::CreateRecordingBackend(be, record.c_str(), g_rt.ini.GetInt(L"debug", L"record_frames", 0), g_display.hwnd, s);
        g_display.backend = be;
        LOGI("display: %s backend started (msaa=%d anisotropy=%d mipmaps=%d vsync=%d)", be->Name(), s.msaa, s.anisotropy, (int)s.mipmaps, (int)s.vsync);
        LOGI("display: picture options: supersampling=%.2f smooth_textures=%d deband=%d sharpen=%.2f brightness=%.2f contrast=%.2f saturation=%.2f glow=%.2f ambient_occlusion=%.2f",
             s.supersample, (int)s.smoothTextures, (int)s.deband, s.sharpen, s.brightness, s.contrast, s.saturation, s.bloom, s.ambientOcclusion);
        if (s.lighting) {
            static const char* const kLevels[4] = {"low", "medium", "high", "ultra"};
            LOGI("display: lighting=raytraced asked for, quality %s (rays per pixel %d, toward the sun %d, into the sky %d: 0 or -1 = as the quality says; exposure %.2f)",
                 kLevels[s.lightingQuality & 3], s.lightingRays, s.shadowRays, s.skyRays, s.exposure);
            LOGI("display: clouds %s, haze %s", s.clouds == 1 ? "volumetric" : s.clouds == 2 ? "off" : s.clouds == 3 ? "as the game's own option says, and then volumetric" : "the game's own",
                 s.haze ? "volumetric" : "the game's own");
        }
    }
    if (!g_display.backend->SetFrameSize(frameW, frameH)) return false;
    return AllocOverlay(frameW, frameH);
}

namespace {

// Optional frame-rate cap ([display] fps_cap, 0 = none). Sleeps most of the wait, spins the last part.
void LimitFrameRate() {
    static int cap = -1;
    static LARGE_INTEGER freq, next;
    if (cap < 0) {
        cap = std::max(0, g_rt.ini.GetInt(L"display", L"fps_cap", 0));
        QueryPerformanceFrequency(&freq);
        QueryPerformanceCounter(&next);
        if (cap > 0) timeBeginPeriod(1);
    }
    if (cap <= 0) return;
    LONGLONG step = freq.QuadPart / cap;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    next.QuadPart += step;
    if (next.QuadPart < now.QuadPart - step) next.QuadPart = now.QuadPart;   // fell behind: do not try to catch up
    for (;;) {
        QueryPerformanceCounter(&now);
        LONGLONG left = next.QuadPart - now.QuadPart;
        if (left <= 0) break;
        if (left * 1000 / freq.QuadPart >= 2) Sleep(1);
        else YieldProcessor();
    }
}

}  // namespace

void PresentFrame() {
    gfx::Backend* be = g_display.backend;
    if (!be) return;
    CompositeOverlay();   // anything written after the last unlock

    std::wstring cap;
    if (TakeCaptureRequest(cap)) {
        std::vector<uint32_t> px;
        int w = 0, h = 0;
        be->Label(Narrow(cap).c_str());
        bool ok = be->ReadFrame(px, w, h);
        std::wstring path = CapturePath(cap);
        if (ok) ok = SavePngBGRA(path.c_str(), w, h, px.data(), w * 4, g_rt.ini.GetInt(L"debug", L"capture_max", 1600));
        LOGI("display: captured %dx%d frame %u to %s (%s)", w, h, g_display.frameNo, Narrow(path).c_str(), ok ? "ok" : "FAILED");
    }

    gfx::PresentRect r = be->Present();
    scene::ProbeFrame();
    scene::CaptureFrame();
    if (g_place.boxed) {
        // the mouse is over the picture's rectangle, not over the whole frame
        int x = r.x + (int)std::lround(g_place.rect.x * r.w), y = r.y + (int)std::lround(g_place.rect.y * r.h);
        int w = (int)std::lround(g_place.rect.w * r.w), h = (int)std::lround(g_place.rect.h * r.h);
        window::SetFrameMapping(be->FrameWidth(), be->FrameHeight(), x, y, w, h);
    } else {
        window::SetFrameMapping(be->FrameWidth(), be->FrameHeight(), r.x, r.y, r.w, r.h);
    }

    if (g_display.sceneThisFrame && !g_place.sceneBoxed) g_place.besideDirty = true;
    g_rt.lastFrameHadScene = g_display.sceneThisFrame ? 1 : 0;
    InterlockedIncrement(&g_rt.framesPresented);
    ++g_stats.frames;
    if (g_display.sceneThisFrame) ++g_stats.scenes;
    g_display.sceneThisFrame = false;
    ++g_display.frameNo;

    DWORD now = GetTickCount();
    if (g_stats.tick == 0) g_stats.tick = now;
    if (now - g_stats.tick >= 5000) {
        double secs = (now - g_stats.tick) / 1000.0;
        LOGD("display: %.1f fps (%u frames, %u with 3D), overlay %u times, %.1f rectangles and %.0f pixels per frame", g_stats.frames / secs,
             g_stats.frames, g_stats.scenes, g_stats.overlays, g_stats.frames ? (double)g_stats.rects / g_stats.frames : 0.0,
             g_stats.frames ? (double)g_stats.pixels / g_stats.frames : 0.0);
        g_stats = Stats();
        g_stats.tick = now;
    }
    LimitFrameRate();
}

}  // namespace hw::dd
