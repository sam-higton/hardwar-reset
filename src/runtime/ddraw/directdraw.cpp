// The DirectDraw object (IDirectDraw, IDirectDraw4) with its Direct3D side (IDirect3D3), and the clipper.
#include <algorithm>
#include <cstring>

#include "boot/window.h"
#include "ddraw/dd.h"
#include "runtime.h"

#include "d3d/caps_blobs.inc"

namespace hw::dd {

namespace {

// What the system reported on the machine the capability data was recorded on; the game was
// seen to run with exactly these figures.
const DWORD kVidMemTotal = 0xFFFF0000u;
const DWORD kVidMemFree = 0xFD5C0000u;

void DesktopSize(int& w, int& h) {
    HMONITOR mon = MonitorFromWindow(g_display.hwnd, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi = {sizeof(mi)};
    if (GetMonitorInfoW(mon, &mi)) {
        w = mi.rcMonitor.right - mi.rcMonitor.left;
        h = mi.rcMonitor.bottom - mi.rcMonitor.top;
    } else {
        w = GetSystemMetrics(SM_CXSCREEN);
        h = GetSystemMetrics(SM_CYSCREEN);
    }
}

void CurrentMode(int& w, int& h) {
    if (g_display.modeW > 0 && g_display.modeH > 0) {
        w = g_display.modeW;
        h = g_display.modeH;
    } else {
        DesktopSize(w, h);
    }
}

void FillModeDesc(DDSURFACEDESC2& d, int w, int h) {
    memset(&d, 0, sizeof(d));
    d.dwSize = sizeof(d);
    d.dwFlags = DDSD_HEIGHT | DDSD_WIDTH | DDSD_PITCH | DDSD_PIXELFORMAT | DDSD_REFRESHRATE;
    d.dwWidth = (DWORD)w;
    d.dwHeight = (DWORD)h;
    d.lPitch = w * 4;
    d.dwRefreshRate = 60;
    SetDisplayFormat(d.ddpfPixelFormat);
}

HRESULT CopyCaps(LPDDCAPS out) {
    if (!out) return DD_OK;
    DWORD size = out->dwSize;
    if (size < 16) return DDERR_INVALIDPARAMS;
    DDCAPS full;
    memset(&full, 0, sizeof(full));
    memcpy(&full, kDDCapsDriver, std::min(sizeof(full), sizeof(kDDCapsDriver)));
    full.dwVidMemTotal = kVidMemTotal;
    full.dwVidMemFree = kVidMemFree;
    memset(out, 0, size);
    memcpy(out, &full, std::min<size_t>(size, sizeof(full)));
    out->dwSize = size;
    return DD_OK;
}

HRESULT SetCoop(HWND hwnd, DWORD flags) {
    if (hwnd) {
        g_display.hwnd = hwnd;
        window::Attach(hwnd);
    }
    g_display.exclusive = (flags & (DDSCL_EXCLUSIVE | DDSCL_FULLSCREEN)) != 0;
    LOGI("ddraw: cooperative level %s (window %p, flags %lX)", g_display.exclusive ? "exclusive fullscreen" : "normal", (void*)hwnd, flags);
    return DD_OK;
}

// ---- clipper -----------------------------------------------------------------------------------
class Clipper final : public IDirectDrawClipperStub {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (!out) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDirectDrawClipper) {
            *out = this;
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)InterlockedIncrement(&ref_); }
    ULONG STDMETHODCALLTYPE Release() override {
        LONG n = InterlockedDecrement(&ref_);
        if (n == 0) delete this;
        return (ULONG)n;
    }
    HRESULT STDMETHODCALLTYPE GetHWnd(HWND* out) override {
        if (!out) return DDERR_INVALIDPARAMS;
        *out = hwnd_;
        return DD_OK;
    }
    HRESULT STDMETHODCALLTYPE Initialize(LPDIRECTDRAW, DWORD) override { return DDERR_ALREADYINITIALIZED; }
    HRESULT STDMETHODCALLTYPE IsClipListChanged(BOOL* out) override {
        if (out) *out = FALSE;
        return DD_OK;
    }
    HRESULT STDMETHODCALLTYPE SetClipList(LPRGNDATA, DWORD) override { return DD_OK; }
    HRESULT STDMETHODCALLTYPE SetHWnd(DWORD, HWND hwnd) override {
        hwnd_ = hwnd;
        if (hwnd && !g_display.hwnd) {
            g_display.hwnd = hwnd;
            window::Attach(hwnd);
        }
        return DD_OK;
    }

private:
    LONG ref_ = 1;
    HWND hwnd_ = nullptr;
};

}  // namespace

// ---- DirectDraw ----------------------------------------------------------------------------------
class DirectDraw {
public:
    DirectDraw() {
        v1.o = this;
        v4.o = this;
        d3d.o = this;
    }

    HRESULT Query(REFIID riid, void** out) {
        if (!out) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDirectDraw) *out = static_cast<IDirectDraw*>(&v1);
        else if (riid == IID_IDirectDraw4) *out = static_cast<IDirectDraw4*>(&v4);
        else if (riid == IID_IDirect3D3) *out = static_cast<IDirect3D3*>(&d3d);
        else {
            *out = nullptr;
            LOGI("ddraw: DirectDraw asked for an interface that is not implemented (%08lX-%04X-%04X)", riid.Data1, riid.Data2, riid.Data3);
            return E_NOINTERFACE;
        }
        Ref();
        return S_OK;
    }
    ULONG Ref() { return (ULONG)InterlockedIncrement(&ref_); }
    ULONG Unref() {
        // The object stays alive for the life of the process: devices and surfaces refer to the display it owns.
        LONG n = InterlockedDecrement(&ref_);
        return (ULONG)std::max<LONG>(n, 0);
    }

    HRESULT CreateSurface(LPDDSURFACEDESC2 in, LPDIRECTDRAWSURFACE4* out);
    HRESULT EnumModes(LPDDSURFACEDESC2 filter, LPVOID ctx, LPDDENUMMODESCALLBACK2 cb);

    struct V1 final : IDirectDrawStub {
        DirectDraw* o = nullptr;
        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override { return o->Query(riid, out); }
        ULONG STDMETHODCALLTYPE AddRef() override { return o->Ref(); }
        ULONG STDMETHODCALLTYPE Release() override { return o->Unref(); }
        HRESULT STDMETHODCALLTYPE Compact() override { return DD_OK; }
        HRESULT STDMETHODCALLTYPE FlipToGDISurface() override { return DD_OK; }
        HRESULT STDMETHODCALLTYPE GetCaps(LPDDCAPS drv, LPDDCAPS hel) override {
            HRESULT hr = CopyCaps(drv);
            return FAILED(hr) ? hr : CopyCaps(hel);
        }
        HRESULT STDMETHODCALLTYPE RestoreDisplayMode() override {
            g_display.modeW = g_display.modeH = 0;
            return DD_OK;
        }
        HRESULT STDMETHODCALLTYPE SetCooperativeLevel(HWND hwnd, DWORD flags) override { return SetCoop(hwnd, flags); }
        HRESULT STDMETHODCALLTYPE WaitForVerticalBlank(DWORD, HANDLE) override { return DD_OK; }
    } v1;

    struct V4 final : IDirectDraw4Stub {
        DirectDraw* o = nullptr;
        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override { return o->Query(riid, out); }
        ULONG STDMETHODCALLTYPE AddRef() override { return o->Ref(); }
        ULONG STDMETHODCALLTYPE Release() override { return o->Unref(); }
        HRESULT STDMETHODCALLTYPE Compact() override { return DD_OK; }
        HRESULT STDMETHODCALLTYPE CreateClipper(DWORD, LPDIRECTDRAWCLIPPER* out, IUnknown*) override {
            if (!out) return DDERR_INVALIDPARAMS;
            *out = new Clipper();
            return DD_OK;
        }
        HRESULT STDMETHODCALLTYPE CreateSurface(LPDDSURFACEDESC2 d, LPDIRECTDRAWSURFACE4* out, IUnknown*) override { return o->CreateSurface(d, out); }
        HRESULT STDMETHODCALLTYPE EnumDisplayModes(DWORD, LPDDSURFACEDESC2 filter, LPVOID ctx, LPDDENUMMODESCALLBACK2 cb) override {
            return o->EnumModes(filter, ctx, cb);
        }
        HRESULT STDMETHODCALLTYPE FlipToGDISurface() override { return DD_OK; }
        HRESULT STDMETHODCALLTYPE GetCaps(LPDDCAPS drv, LPDDCAPS hel) override {
            HRESULT hr = CopyCaps(drv);
            return FAILED(hr) ? hr : CopyCaps(hel);
        }
        HRESULT STDMETHODCALLTYPE GetDisplayMode(LPDDSURFACEDESC2 d) override {
            if (!d || d->dwSize < sizeof(DDSURFACEDESC)) return DDERR_INVALIDPARAMS;
            int w, h;
            CurrentMode(w, h);
            DDSURFACEDESC2 m;
            FillModeDesc(m, w, h);
            DWORD size = d->dwSize;
            memcpy(d, &m, std::min<DWORD>(size, sizeof(m)));
            d->dwSize = size;
            return DD_OK;
        }
        HRESULT STDMETHODCALLTYPE GetFourCCCodes(LPDWORD count, LPDWORD) override {
            if (count) *count = 0;
            return DD_OK;
        }
        HRESULT STDMETHODCALLTYPE GetMonitorFrequency(LPDWORD hz) override {
            if (!hz) return DDERR_INVALIDPARAMS;
            *hz = 60;
            return DD_OK;
        }
        HRESULT STDMETHODCALLTYPE GetVerticalBlankStatus(LPBOOL in) override {
            if (in) *in = FALSE;
            return DD_OK;
        }
        HRESULT STDMETHODCALLTYPE Initialize(GUID*) override { return DDERR_ALREADYINITIALIZED; }
        HRESULT STDMETHODCALLTYPE RestoreDisplayMode() override {
            g_display.modeW = g_display.modeH = 0;
            return DD_OK;
        }
        HRESULT STDMETHODCALLTYPE SetCooperativeLevel(HWND hwnd, DWORD flags) override { return SetCoop(hwnd, flags); }
        HRESULT STDMETHODCALLTYPE SetDisplayMode(DWORD w, DWORD h, DWORD bpp, DWORD refresh, DWORD) override {
            LOGI("ddraw: display mode %lux%lu, %lu bits (%lu Hz) requested; the real display mode is left alone", w, h, bpp, refresh);
            if (bpp != 32) {
                LOGE("ddraw: only 32-bit display modes are supported");
                return DDERR_INVALIDMODE;
            }
            g_display.modeW = (int)w;
            g_display.modeH = (int)h;
            return DD_OK;
        }
        HRESULT STDMETHODCALLTYPE WaitForVerticalBlank(DWORD, HANDLE) override { return DD_OK; }
        HRESULT STDMETHODCALLTYPE GetAvailableVidMem(LPDDSCAPS2, LPDWORD total, LPDWORD free) override {
            if (total) *total = kVidMemTotal;
            if (free) *free = kVidMemFree;
            return DD_OK;
        }
        HRESULT STDMETHODCALLTYPE RestoreAllSurfaces() override { return DD_OK; }
        HRESULT STDMETHODCALLTYPE TestCooperativeLevel() override { return DD_OK; }
        HRESULT STDMETHODCALLTYPE GetDeviceIdentifier(LPDDDEVICEIDENTIFIER id, DWORD) override {
            if (!id) return DDERR_INVALIDPARAMS;
            memset(id, 0, sizeof(*id));
            strcpy(id->szDriver, "hardwar-reset");
            strcpy(id->szDescription, "Hardwar Reset (Direct3D 11)");
            return DD_OK;
        }
    } v4;

    struct D3D final : IDirect3D3Stub {
        DirectDraw* o = nullptr;
        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override { return o->Query(riid, out); }
        ULONG STDMETHODCALLTYPE AddRef() override { return o->Ref(); }
        ULONG STDMETHODCALLTYPE Release() override { return o->Unref(); }

        // Same list, in the same order, as the system gives the game: software emulation, then the hardware device.
        HRESULT STDMETHODCALLTYPE EnumDevices(LPD3DENUMDEVICESCALLBACK cb, LPVOID ctx) override {
            if (!cb) return DDERR_INVALIDPARAMS;
            struct Entry {
                GUID guid;
                const char* desc;
                const char* name;
                bool hal;
            };
            const Entry entries[] = {
                {IID_IDirect3DRGBDevice, "Microsoft Direct3D RGB Software Emulation", "RGB Emulation", false},
                {IID_IDirect3DHALDevice, "Microsoft Direct3D Hardware acceleration through Direct3D HAL", "Direct3D HAL", true},
            };
            for (const Entry& e : entries) {
                GUID guid = e.guid;
                char desc[128], name[64];
                strcpy(desc, e.desc);
                strcpy(name, e.name);
                D3DDEVICEDESC hw, hel;
                hw.dwSize = hel.dwSize = sizeof(D3DDEVICEDESC);
                FillDeviceDesc(e.hal, true, &hw);
                FillDeviceDesc(e.hal, false, &hel);
                if (cb(&guid, desc, name, &hw, &hel, ctx) != D3DENUMRET_OK) break;
            }
            return D3D_OK;
        }
        HRESULT STDMETHODCALLTYPE CreateViewport(LPDIRECT3DVIEWPORT3* out, LPUNKNOWN) override { return dd::CreateViewport(out); }
        HRESULT STDMETHODCALLTYPE FindDevice(LPD3DFINDDEVICESEARCH, LPD3DFINDDEVICERESULT r) override {
            if (!r) return DDERR_INVALIDPARAMS;
            r->guid = IID_IDirect3DHALDevice;
            r->ddHwDesc.dwSize = r->ddSwDesc.dwSize = sizeof(D3DDEVICEDESC);
            FillDeviceDesc(true, true, &r->ddHwDesc);
            FillDeviceDesc(true, false, &r->ddSwDesc);
            return D3D_OK;
        }
        HRESULT STDMETHODCALLTYPE CreateDevice(REFCLSID, LPDIRECTDRAWSURFACE4 target, LPDIRECT3DDEVICE3* out, LPUNKNOWN) override {
            return dd::CreateDevice(static_cast<Surface*>(target), this, out);
        }
        HRESULT STDMETHODCALLTYPE EnumZBufferFormats(REFCLSID, LPD3DENUMPIXELFORMATSCALLBACK cb, LPVOID ctx) override {
            if (!cb) return DDERR_INVALIDPARAMS;
            struct Z {
                DWORD flags, bits, stencilBits, zMask, stencilMask;
            };
            const Z list[] = {
                {DDPF_ZBUFFER, 16, 0, 0x0000FFFF, 0},
                {DDPF_ZBUFFER, 32, 0, 0xFFFFFF00, 0},
                {DDPF_ZBUFFER | DDPF_STENCILBUFFER, 32, 8, 0xFFFFFF00, 0x000000FF},
                {DDPF_ZBUFFER | DDPF_STENCILBUFFER, 32, 8, 0x00FFFFFF, 0xFF000000},
                {DDPF_ZBUFFER, 32, 0, 0x00FFFFFF, 0},
                {DDPF_ZBUFFER, 24, 0, 0x00FFFFFF, 0},
            };
            for (const Z& z : list) {
                DDPIXELFORMAT pf;
                memset(&pf, 0, sizeof(pf));
                pf.dwSize = sizeof(pf);
                pf.dwFlags = z.flags;
                pf.dwZBufferBitDepth = z.bits;
                pf.dwStencilBitDepth = z.stencilBits;
                pf.dwZBitMask = z.zMask;
                pf.dwStencilBitMask = z.stencilMask;
                if (cb(&pf, ctx) != D3DENUMRET_OK) break;
            }
            return D3D_OK;
        }
        HRESULT STDMETHODCALLTYPE EvictManagedTextures() override { return D3D_OK; }
    } d3d;

private:
    LONG ref_ = 1;
};

HRESULT DirectDraw::EnumModes(LPDDSURFACEDESC2 filter, LPVOID ctx, LPDDENUMMODESCALLBACK2 cb) {
    if (!cb) return DDERR_INVALIDPARAMS;
    int dw, dh;
    DesktopSize(dw, dh);
    std::vector<std::pair<int, int>> modes = {{640, 480},   {800, 600},   {1024, 768},  {1152, 864},  {1280, 720},  {1280, 960},  {1280, 1024},
                                              {1600, 900},  {1600, 1200}, {1920, 1080}, {1920, 1200}, {2560, 1080}, {2560, 1440}, {3440, 1440},
                                              {3840, 1080}, {3840, 1600}, {3840, 2160}, {5120, 1440}, {5120, 2160}, {dw, dh}};
    if (g_display.modeW > 0) modes.push_back({g_display.modeW, g_display.modeH});
    std::sort(modes.begin(), modes.end());
    modes.erase(std::unique(modes.begin(), modes.end()), modes.end());
    for (auto& m : modes) {
        if (filter && (filter->dwFlags & DDSD_WIDTH) && (int)filter->dwWidth != m.first) continue;
        if (filter && (filter->dwFlags & DDSD_HEIGHT) && (int)filter->dwHeight != m.second) continue;
        if (filter && (filter->dwFlags & DDSD_PIXELFORMAT) && filter->ddpfPixelFormat.dwRGBBitCount != 32) continue;
        DDSURFACEDESC2 d;
        FillModeDesc(d, m.first, m.second);
        if (cb(&d, ctx) != DDENUMRET_OK) break;
    }
    return DD_OK;
}

HRESULT DirectDraw::CreateSurface(LPDDSURFACEDESC2 in, LPDIRECTDRAWSURFACE4* out) {
    if (!in || !out || in->dwSize < sizeof(DDSURFACEDESC)) return DDERR_INVALIDPARAMS;
    *out = nullptr;
    DDSURFACEDESC2 d;
    memset(&d, 0, sizeof(d));
    memcpy(&d, in, std::min<DWORD>(in->dwSize, sizeof(d)));
    d.dwSize = sizeof(d);
    if (!(d.dwFlags & DDSD_CAPS)) d.ddsCaps.dwCaps = 0;
    DWORD caps = d.ddsCaps.dwCaps;

    if (caps & DDSCAPS_PRIMARYSURFACE) {
        int w, h;
        if (g_display.exclusive) CurrentMode(w, h);
        else DesktopSize(w, h);
        DWORD backs = (d.dwFlags & DDSD_BACKBUFFERCOUNT) ? d.dwBackBufferCount : 0;

        DDSURFACEDESC2 p;
        memset(&p, 0, sizeof(p));
        p.dwSize = sizeof(p);
        p.dwFlags = DDSD_CAPS | DDSD_HEIGHT | DDSD_WIDTH | DDSD_PIXELFORMAT | (backs ? DDSD_BACKBUFFERCOUNT : 0);
        p.dwWidth = (DWORD)w;
        p.dwHeight = (DWORD)h;
        p.dwBackBufferCount = backs;
        p.ddsCaps.dwCaps = caps | DDSCAPS_VISIBLE | DDSCAPS_VIDEOMEMORY | DDSCAPS_LOCALVIDMEM | (backs ? DDSCAPS_FRONTBUFFER | DDSCAPS_FLIP | DDSCAPS_COMPLEX : 0);
        SetDisplayFormat(p.ddpfPixelFormat);
        Surface* primary = new Surface(SurfKind::Primary, p);

        if (backs) {
            // The back buffer of a flipping screen is where the game composes its frame.
            if (!StartBackend(w, h)) {
                primary->Release();
                return DDERR_GENERIC;
            }
            DDSURFACEDESC2 b = p;
            b.dwFlags = DDSD_CAPS | DDSD_HEIGHT | DDSD_WIDTH | DDSD_PIXELFORMAT;
            b.dwBackBufferCount = 0;
            b.ddsCaps.dwCaps = DDSCAPS_BACKBUFFER | DDSCAPS_FLIP | DDSCAPS_COMPLEX | DDSCAPS_VIDEOMEMORY | DDSCAPS_LOCALVIDMEM | (caps & DDSCAPS_3DDEVICE);
            Surface* back = new Surface(SurfKind::Frame, b);
            g_display.frame = back;
            primary->SetBack(back);
        }
        LOGI("ddraw: screen surface %dx%d%s", w, h, backs ? " with a back buffer (the frame)" : "");
        *out = primary;
        return DD_OK;
    }

    if (!(d.dwFlags & DDSD_WIDTH) || !(d.dwFlags & DDSD_HEIGHT) || d.dwWidth == 0 || d.dwHeight == 0) {
        LOGI("ddraw: CreateSurface without a size (caps %lX)", caps);
        return DDERR_INVALIDPARAMS;
    }
    if (!(d.dwFlags & DDSD_PIXELFORMAT)) {
        SetDisplayFormat(d.ddpfPixelFormat);
        d.dwFlags |= DDSD_PIXELFORMAT;
    }

    SurfKind kind;
    if (caps & DDSCAPS_ZBUFFER) {
        kind = SurfKind::ZBuffer;
    } else if (caps & DDSCAPS_TEXTURE) {
        kind = SurfKind::Texture;
    } else if (caps & DDSCAPS_3DDEVICE) {
        // The windowed game composes its frame in an off-screen surface it later copies to the screen.
        if (d.ddpfPixelFormat.dwRGBBitCount != 32) {
            LOGE("ddraw: the game asked for a %lu-bit frame; only 32-bit is supported", d.ddpfPixelFormat.dwRGBBitCount);
            return DDERR_INVALIDPIXELFORMAT;
        }
        if (!StartBackend((int)d.dwWidth, (int)d.dwHeight)) return DDERR_GENERIC;
        kind = SurfKind::Frame;
    } else {
        kind = SurfKind::Plain;
    }
    if (!(caps & DDSCAPS_SYSTEMMEMORY)) d.ddsCaps.dwCaps |= DDSCAPS_VIDEOMEMORY | DDSCAPS_LOCALVIDMEM;
    Surface* s = new Surface(kind, d);
    if (kind == SurfKind::Frame) {
        g_display.frame = s;
        LOGI("ddraw: off-screen frame surface %lux%lu", d.dwWidth, d.dwHeight);
    }
    *out = s;
    return DD_OK;
}

HRESULT CreateDirectDraw(void** out) {
    if (!out) return DDERR_INVALIDPARAMS;
    if (!g_display.ddraw) g_display.ddraw = new DirectDraw();
    else g_display.ddraw->Ref();
    *out = static_cast<IDirectDraw*>(&g_display.ddraw->v1);
    return DD_OK;
}

// ---- capability data shared with the device ------------------------------------------------------
void FillDeviceDesc(bool hal, bool hw, D3DDEVICEDESC* out) {
    if (!out) return;
    DWORD size = out->dwSize ? out->dwSize : sizeof(D3DDEVICEDESC);
    const unsigned char* blob = hal ? (hw ? kHalDeviceHw : kHalDeviceHel) : (hw ? kRgbDeviceHw : kRgbDeviceHel);
    memset(out, 0, size);
    memcpy(out, blob, std::min<size_t>(size, sizeof(kHalDeviceHw)));
    out->dwSize = size;
}

HRESULT EnumHalTextureFormats(LPD3DENUMPIXELFORMATSCALLBACK cb, LPVOID ctx) {
    if (!cb) return DDERR_INVALIDPARAMS;
    struct T {
        DWORD flags, bits, r, g, b, a;
    };
    // The formats the system offers first, in its order; the game picks from these.
    const T list[] = {
        {DDPF_RGB, 16, 0x7C00, 0x03E0, 0x001F, 0},
        {DDPF_RGB | DDPF_ALPHAPIXELS, 16, 0x7C00, 0x03E0, 0x001F, 0x8000},
        {DDPF_RGB | DDPF_ALPHAPIXELS, 16, 0x0F00, 0x00F0, 0x000F, 0xF000},
        {DDPF_RGB, 16, 0xF800, 0x07E0, 0x001F, 0},
        {DDPF_RGB, 32, 0x00FF0000, 0x0000FF00, 0x000000FF, 0},
        {DDPF_RGB | DDPF_ALPHAPIXELS, 32, 0x00FF0000, 0x0000FF00, 0x000000FF, 0xFF000000},
    };
    for (const T& t : list) {
        DDPIXELFORMAT pf;
        memset(&pf, 0, sizeof(pf));
        pf.dwSize = sizeof(pf);
        pf.dwFlags = t.flags;
        pf.dwRGBBitCount = t.bits;
        pf.dwRBitMask = t.r;
        pf.dwGBitMask = t.g;
        pf.dwBBitMask = t.b;
        pf.dwRGBAlphaBitMask = t.a;
        if (cb(&pf, ctx) != D3DENUMRET_OK) break;
    }
    return D3D_OK;
}

}  // namespace hw::dd
