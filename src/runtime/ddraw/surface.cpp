// DirectDraw surfaces: the screen, the frame, depth buffers, textures and plain off-screen surfaces.
#include <algorithm>
#include <cstring>

#include "ddraw/dd.h"
#include "runtime.h"

namespace hw::dd {

// ---------------------------------------------------------------------------------------------
// Pixel formats
// ---------------------------------------------------------------------------------------------
void SetDisplayFormat(DDPIXELFORMAT& pf) {
    memset(&pf, 0, sizeof(pf));
    pf.dwSize = sizeof(pf);
    pf.dwFlags = DDPF_RGB;
    pf.dwRGBBitCount = 32;
    pf.dwRBitMask = 0x00FF0000;
    pf.dwGBitMask = 0x0000FF00;
    pf.dwBBitMask = 0x000000FF;
}

namespace {

struct Chan {
    int shift = 0, bits = 0;
    DWORD mask = 0;
};

Chan ChanOf(DWORD mask) {
    Chan c;
    c.mask = mask;
    if (!mask) return c;
    while (!(mask & 1)) {
        mask >>= 1;
        ++c.shift;
    }
    while (mask & 1) {
        mask >>= 1;
        ++c.bits;
    }
    return c;
}

inline uint32_t Expand(const Chan& c, DWORD v) {
    if (c.bits == 0) return 0;
    uint32_t x = (v & c.mask) >> c.shift;
    if (c.bits == 8) return x;
    if (c.bits > 8) return x >> (c.bits - 8);
    uint32_t max = (1u << c.bits) - 1;
    return (x * 255 + max / 2) / max;
}

struct Format {
    Chan r, g, b, a;
    bool alpha = false;
    int bits = 0;
};

Format FormatOf(const DDPIXELFORMAT& pf) {
    Format f;
    f.bits = (int)pf.dwRGBBitCount;
    f.r = ChanOf(pf.dwRBitMask);
    f.g = ChanOf(pf.dwGBitMask);
    f.b = ChanOf(pf.dwBBitMask);
    f.alpha = (pf.dwFlags & DDPF_ALPHAPIXELS) && pf.dwRGBAlphaBitMask;
    if (f.alpha) f.a = ChanOf(pf.dwRGBAlphaBitMask);
    return f;
}

inline uint32_t ToBGRA(const Format& f, DWORD v) {
    return (f.alpha ? Expand(f.a, v) << 24 : 0xFF000000u) | Expand(f.r, v) << 16 | Expand(f.g, v) << 8 | Expand(f.b, v);
}

// 16-bit formats go through a 65536-entry table, built once per format.
struct Lut16 {
    DWORD r = 0, g = 0, b = 0, a = 0;
    std::vector<uint32_t> table;
};
std::vector<Lut16*> g_luts;

const uint32_t* LutFor(const DDPIXELFORMAT& pf) {
    DWORD a = (pf.dwFlags & DDPF_ALPHAPIXELS) ? pf.dwRGBAlphaBitMask : 0;
    for (Lut16* l : g_luts)
        if (l->r == pf.dwRBitMask && l->g == pf.dwGBitMask && l->b == pf.dwBBitMask && l->a == a) return l->table.data();
    Lut16* l = new Lut16();
    l->r = pf.dwRBitMask;
    l->g = pf.dwGBitMask;
    l->b = pf.dwBBitMask;
    l->a = a;
    l->table.resize(65536);
    Format f = FormatOf(pf);
    for (DWORD v = 0; v < 65536; ++v) l->table[v] = ToBGRA(f, v);
    g_luts.push_back(l);
    return l->table.data();
}

void LogOnce(bool& flag, const char* text) {
    if (flag) return;
    flag = true;
    LOGI("ddraw: %s", text);
}

}  // namespace

void ConvertRowToBGRA(const DDPIXELFORMAT& pf, const void* src, uint32_t* dst, int count, bool keyed, DWORD key) {
    int bits = (int)pf.dwRGBBitCount;
    if (bits == 16) {
        const uint32_t* lut = LutFor(pf);
        const uint16_t* s = (const uint16_t*)src;
        if (!keyed) {
            for (int i = 0; i < count; ++i) dst[i] = lut[s[i]];
        } else {
            for (int i = 0; i < count; ++i) dst[i] = s[i] == (uint16_t)key ? (lut[s[i]] & 0x00FFFFFF) : lut[s[i]];
        }
    } else if (bits == 32) {
        const uint32_t* s = (const uint32_t*)src;
        bool fast = pf.dwRBitMask == 0xFF0000 && pf.dwGBitMask == 0xFF00 && pf.dwBBitMask == 0xFF;
        bool alpha = (pf.dwFlags & DDPF_ALPHAPIXELS) && pf.dwRGBAlphaBitMask == 0xFF000000;
        Format f = FormatOf(pf);
        for (int i = 0; i < count; ++i) {
            uint32_t v = fast ? (alpha ? s[i] : (s[i] | 0xFF000000u)) : ToBGRA(f, s[i]);
            if (keyed && s[i] == key) v &= 0x00FFFFFF;
            dst[i] = v;
        }
    } else if (bits == 24) {
        const uint8_t* s = (const uint8_t*)src;
        Format f = FormatOf(pf);
        for (int i = 0; i < count; ++i) {
            DWORD v = (DWORD)s[i * 3] | (DWORD)s[i * 3 + 1] << 8 | (DWORD)s[i * 3 + 2] << 16;
            dst[i] = keyed && v == key ? (ToBGRA(f, v) & 0x00FFFFFF) : ToBGRA(f, v);
        }
    } else {
        for (int i = 0; i < count; ++i) dst[i] = 0xFFFF00FF;   // palettised and other formats: not used by the game
    }
}

// ---------------------------------------------------------------------------------------------
// Surface
// ---------------------------------------------------------------------------------------------
Surface::Surface(SurfKind kind, const DDSURFACEDESC2& desc) : kind_(kind), desc_(desc) { tex_.owner = this; }

Surface::~Surface() {
    if (g_display.frame == this) g_display.frame = nullptr;
    if (gpuTex_ && g_display.backend && gpuGeneration_ == g_display.backend->Generation()) g_display.backend->DestroyTexture(gpuTex_);
    if (back_) back_->Release();
    if (depth_) depth_->Release();
    if (clipper_) clipper_->Release();
}

HRESULT Surface::QueryInterface(REFIID riid, void** out) {
    if (!out) return E_POINTER;
    if (riid == IID_IUnknown || riid == IID_IDirectDrawSurface4) {
        *out = static_cast<IDirectDrawSurface4*>(this);
    } else if (riid == IID_IDirect3DTexture2) {
        *out = static_cast<IDirect3DTexture2*>(&tex_);
    } else {
        *out = nullptr;
        LOGI("ddraw: surface asked for an interface that is not implemented (%08lX-%04X-%04X)", riid.Data1, riid.Data2, riid.Data3);
        return E_NOINTERFACE;
    }
    AddRef();
    return S_OK;
}

ULONG Surface::AddRef() { return (ULONG)InterlockedIncrement(&ref_); }

ULONG Surface::Release() {
    LONG n = InterlockedDecrement(&ref_);
    if (n == 0) delete this;
    return (ULONG)n;
}

void Surface::SetBack(Surface* back) {
    if (back_) back_->Release();
    back_ = back;
}

Surface* Surface::FromTexture(LPDIRECT3DTEXTURE2 t) { return t ? static_cast<Tex2*>(t)->owner : nullptr; }

void Surface::AllocPixels() {
    int bits = std::max(8, (int)desc_.ddpfPixelFormat.dwRGBBitCount);   // same field as dwZBufferBitDepth
    pitch_ = (((int)desc_.dwWidth * bits / 8) + 3) & ~3;
    pixels_.assign((size_t)pitch_ * desc_.dwHeight, 0);
}

HRESULT Surface::Lock(LPRECT rect, LPDDSURFACEDESC2 d, DWORD, HANDLE) {
    if (!d || d->dwSize < sizeof(DDSURFACEDESC)) return DDERR_INVALIDPARAMS;
    BYTE* base;
    int pitch;
    if (kind_ == SurfKind::Frame || (kind_ == SurfKind::Primary && g_display.exclusive && g_display.frame)) {
        base = (BYTE*)OverlayPixels();
        pitch = OverlayPitch();
        if (!base) return DDERR_GENERIC;
    } else if (kind_ == SurfKind::Primary) {
        static bool warned = false;
        LogOnce(warned, "the game tried to lock the desktop surface, which is not supported");
        return DDERR_UNSUPPORTED;
    } else {
        if (pixels_.empty()) AllocPixels();
        base = pixels_.data();
        pitch = pitch_;
    }
    RECT r = rect ? *rect : FullRect();
    if (r.left < 0 || r.top < 0 || r.right > (LONG)desc_.dwWidth || r.bottom > (LONG)desc_.dwHeight || r.left >= r.right || r.top >= r.bottom)
        return DDERR_INVALIDRECT;
    int bytes = std::max(1, (int)desc_.ddpfPixelFormat.dwRGBBitCount / 8);
    DWORD size = std::min<DWORD>(d->dwSize, sizeof(DDSURFACEDESC2));
    DWORD callerSize = d->dwSize;
    memcpy(d, &desc_, size);
    d->dwSize = callerSize;
    d->dwFlags |= DDSD_PITCH;
    d->lPitch = pitch;
    d->lpSurface = base + (size_t)r.top * pitch + (size_t)r.left * bytes;
    return DD_OK;
}

HRESULT Surface::Unlock(LPRECT) {
    if (kind_ == SurfKind::Frame || kind_ == SurfKind::Primary) {
        CompositeOverlay();
    } else {
        dirty_ = true;
        ++uniqueness_;
    }
    return DD_OK;
}

HRESULT Surface::FillRect(const RECT& r, DWORD value) {
    if (pixels_.empty()) AllocPixels();
    int bytes = std::max(1, (int)desc_.ddpfPixelFormat.dwRGBBitCount / 8);
    for (LONG y = r.top; y < r.bottom; ++y) {
        BYTE* row = pixels_.data() + (size_t)y * pitch_ + (size_t)r.left * bytes;
        int n = r.right - r.left;
        if (bytes == 4) {
            std::fill_n((uint32_t*)row, n, (uint32_t)value);
        } else if (bytes == 2) {
            std::fill_n((uint16_t*)row, n, (uint16_t)value);
        } else if (bytes == 1) {
            memset(row, (int)value, n);
        } else {
            for (int i = 0; i < n; ++i) memcpy(row + i * 3, &value, 3);
        }
    }
    dirty_ = true;
    ++uniqueness_;
    return DD_OK;
}

// Copies (with nearest-neighbour stretching) from a CPU surface into this one.
HRESULT Surface::CopyFrom(const RECT& dr, Surface* src, const RECT& sr, bool keyed) {
    if (src->kind_ == SurfKind::Frame || src->kind_ == SurfKind::Primary) {
        static bool warned = false;
        LogOnce(warned, "the game tried to copy pixels out of the frame, which is not supported");
        return DDERR_UNSUPPORTED;
    }
    if (src->pixels_.empty()) src->AllocPixels();
    int dw = dr.right - dr.left, dh = dr.bottom - dr.top, sw = sr.right - sr.left, sh = sr.bottom - sr.top;
    if (dw <= 0 || dh <= 0 || sw <= 0 || sh <= 0) return DDERR_INVALIDRECT;
    int sbytes = std::max(1, (int)src->desc_.ddpfPixelFormat.dwRGBBitCount / 8);
    DWORD key = src->srcKey_.dwColorSpaceLowValue;
    keyed = keyed && src->hasSrcKey_;

    bool toFrame = kind_ == SurfKind::Frame || kind_ == SurfKind::Primary;
    if (toFrame) {
        // into the overlay buffer, as the game's own 2D drawing would be: 00RRGGBB
        uint32_t* ov = OverlayPixels();
        if (!ov) return DDERR_GENERIC;
        std::vector<uint32_t> line((size_t)sw);
        for (int y = 0; y < dh; ++y) {
            int sy = sr.top + (int)((long long)y * sh / dh);
            ConvertRowToBGRA(src->desc_.ddpfPixelFormat, src->pixels_.data() + (size_t)sy * src->pitch_ + (size_t)sr.left * sbytes, line.data(), sw,
                             keyed, key);
            uint32_t* out = (uint32_t*)((BYTE*)ov + (size_t)(dr.top + y) * OverlayPitch()) + dr.left;
            for (int x = 0; x < dw; ++x) {
                uint32_t v = line[(size_t)((long long)x * sw / dw)];
                if (keyed && (v >> 24) == 0) continue;
                out[x] = v & 0x00FFFFFF;
            }
        }
        CompositeOverlay();
        return DD_OK;
    }

    if (pixels_.empty()) AllocPixels();
    int dbytes = std::max(1, (int)desc_.ddpfPixelFormat.dwRGBBitCount / 8);
    if (dbytes != sbytes) {
        static bool warned = false;
        LogOnce(warned, "the game copied between surfaces of different pixel sizes, which is not supported");
        return DDERR_UNSUPPORTED;
    }
    for (int y = 0; y < dh; ++y) {
        int sy = sr.top + (int)((long long)y * sh / dh);
        const BYTE* srow = src->pixels_.data() + (size_t)sy * src->pitch_ + (size_t)sr.left * sbytes;
        BYTE* drow = pixels_.data() + (size_t)(dr.top + y) * pitch_ + (size_t)dr.left * dbytes;
        if (dw == sw && !keyed) {
            memcpy(drow, srow, (size_t)dw * dbytes);
            continue;
        }
        for (int x = 0; x < dw; ++x) {
            const BYTE* p = srow + (size_t)((long long)x * sw / dw) * sbytes;
            if (keyed) {
                DWORD v = 0;
                memcpy(&v, p, sbytes);
                if (v == key) continue;
            }
            memcpy(drow + (size_t)x * dbytes, p, dbytes);
        }
    }
    dirty_ = true;
    ++uniqueness_;
    return DD_OK;
}

HRESULT Surface::Blt(LPRECT dst, LPDIRECTDRAWSURFACE4 srcIface, LPRECT srcRect, DWORD flags, LPDDBLTFX fx) {
    Surface* src = static_cast<Surface*>(srcIface);
    RECT full = FullRect();
    RECT dr = dst ? *dst : full;
    bool frameLike = kind_ == SurfKind::Frame || (kind_ == SurfKind::Primary && g_display.exclusive);

    if (flags & DDBLT_COLORFILL) {
        if (!fx) return DDERR_INVALIDPARAMS;
        if (frameLike) {
            if (g_display.backend) g_display.backend->Clear(dst, true, fx->dwFillColor, false, 1.0f);
            return DD_OK;
        }
        if (kind_ == SurfKind::Primary || kind_ == SurfKind::ZBuffer) return DD_OK;
        RECT r;
        if (!IntersectRect(&r, &dr, &full)) return DD_OK;
        return FillRect(r, fx->dwFillColor);
    }
    if (flags & DDBLT_DEPTHFILL) {
        if (!fx) return DDERR_INVALIDPARAMS;
        if (g_display.backend) {
            int bits = std::clamp((int)desc_.ddpfPixelFormat.dwZBufferBitDepth, 1, 32);
            double max = bits >= 32 ? 4294967295.0 : (double)((1u << bits) - 1);
            g_display.backend->Clear(dst, false, 0, true, (float)std::min(1.0, fx->dwFillDepth / max));
        }
        return DD_OK;
    }
    if (!src) return DDERR_INVALIDPARAMS;

    // The windowed game shows each frame by copying it to the screen.
    if (kind_ == SurfKind::Primary && src->kind_ == SurfKind::Frame) {
        PresentFrame();
        return DD_OK;
    }
    if (kind_ == SurfKind::ZBuffer || src->kind_ == SurfKind::ZBuffer) return DD_OK;

    RECT sfull = src->FullRect();
    RECT sr = srcRect ? *srcRect : sfull;
    // clip the destination to the surface, moving the source by the same proportion
    RECT cd;
    if (!IntersectRect(&cd, &dr, &full)) return DD_OK;
    int dw = dr.right - dr.left, dh = dr.bottom - dr.top, sw = sr.right - sr.left, sh = sr.bottom - sr.top;
    if (dw <= 0 || dh <= 0 || sw <= 0 || sh <= 0) return DDERR_INVALIDRECT;
    RECT cs = {sr.left + (LONG)((long long)(cd.left - dr.left) * sw / dw), sr.top + (LONG)((long long)(cd.top - dr.top) * sh / dh),
               sr.left + (LONG)((long long)(cd.right - dr.left) * sw / dw), sr.top + (LONG)((long long)(cd.bottom - dr.top) * sh / dh)};
    RECT cs2;
    if (!IntersectRect(&cs2, &cs, &sfull)) return DD_OK;
    return CopyFrom(cd, src, cs2, (flags & DDBLT_KEYSRC) != 0);
}

HRESULT Surface::BltFast(DWORD x, DWORD y, LPDIRECTDRAWSURFACE4 srcIface, LPRECT srcRect, DWORD trans) {
    Surface* src = static_cast<Surface*>(srcIface);
    if (!src) return DDERR_INVALIDPARAMS;
    RECT sr = srcRect ? *srcRect : src->FullRect();
    RECT dr = {(LONG)x, (LONG)y, (LONG)x + (sr.right - sr.left), (LONG)y + (sr.bottom - sr.top)};
    return Blt(&dr, srcIface, &sr, (trans & DDBLTFAST_SRCCOLORKEY) ? DDBLT_KEYSRC : 0, nullptr);
}

HRESULT Surface::Flip(LPDIRECTDRAWSURFACE4, DWORD) {
    if (kind_ != SurfKind::Primary || !back_) return DDERR_NOTFLIPPABLE;
    PresentFrame();
    return DD_OK;
}

HRESULT Surface::AddAttachedSurface(LPDIRECTDRAWSURFACE4 s) {
    Surface* other = static_cast<Surface*>(s);
    if (!other) return DDERR_INVALIDPARAMS;
    if (other->kind_ != SurfKind::ZBuffer) return DDERR_CANNOTATTACHSURFACE;
    other->AddRef();
    if (depth_) depth_->Release();
    depth_ = other;
    return DD_OK;
}

HRESULT Surface::DeleteAttachedSurface(DWORD, LPDIRECTDRAWSURFACE4 s) {
    if (depth_ && (!s || static_cast<Surface*>(s) == depth_)) {
        depth_->Release();
        depth_ = nullptr;
        return DD_OK;
    }
    return s ? DDERR_SURFACENOTATTACHED : DD_OK;
}

HRESULT Surface::EnumAttachedSurfaces(LPVOID ctx, LPDDENUMSURFACESCALLBACK2 cb) {
    if (!cb) return DDERR_INVALIDPARAMS;
    Surface* list[2] = {back_, depth_};
    for (Surface* s : list) {
        if (!s) continue;
        s->AddRef();   // the callback owns this reference
        DDSURFACEDESC2 d = s->desc_;
        if (cb(s, &d, ctx) != DDENUMRET_OK) break;
    }
    return DD_OK;
}

HRESULT Surface::GetAttachedSurface(LPDDSCAPS2 caps, LPDIRECTDRAWSURFACE4* out) {
    if (!caps || !out) return DDERR_INVALIDPARAMS;
    Surface* found = nullptr;
    if ((caps->dwCaps & DDSCAPS_BACKBUFFER) && back_) found = back_;
    else if ((caps->dwCaps & DDSCAPS_ZBUFFER) && depth_) found = depth_;
    else if ((caps->dwCaps & DDSCAPS_ZBUFFER) && back_ && back_->depth_) found = back_->depth_;
    if (!found) {
        *out = nullptr;
        return DDERR_NOTFOUND;
    }
    found->AddRef();
    *out = found;
    return DD_OK;
}

HRESULT Surface::GetCaps(LPDDSCAPS2 caps) {
    if (!caps) return DDERR_INVALIDPARAMS;
    *caps = desc_.ddsCaps;
    return DD_OK;
}

HRESULT Surface::GetPixelFormat(LPDDPIXELFORMAT pf) {
    if (!pf) return DDERR_INVALIDPARAMS;
    *pf = desc_.ddpfPixelFormat;
    return DD_OK;
}

HRESULT Surface::GetSurfaceDesc(LPDDSURFACEDESC2 d) {
    if (!d || d->dwSize < sizeof(DDSURFACEDESC)) return DDERR_INVALIDPARAMS;
    DWORD callerSize = d->dwSize;
    memcpy(d, &desc_, std::min<DWORD>(callerSize, sizeof(DDSURFACEDESC2)));
    d->dwSize = callerSize;
    d->dwFlags |= DDSD_PITCH;
    bool frameLike = kind_ == SurfKind::Frame || kind_ == SurfKind::Primary;
    d->lPitch = frameLike && OverlayPitch() ? OverlayPitch() : (((int)desc_.dwWidth * std::max(8, (int)desc_.ddpfPixelFormat.dwRGBBitCount) / 8) + 3) & ~3;
    d->lpSurface = nullptr;
    return DD_OK;
}

HRESULT Surface::GetClipper(LPDIRECTDRAWCLIPPER* out) {
    if (!out) return DDERR_INVALIDPARAMS;
    *out = clipper_;
    if (!clipper_) return DDERR_NOCLIPPERATTACHED;
    clipper_->AddRef();
    return DD_OK;
}

HRESULT Surface::SetClipper(LPDIRECTDRAWCLIPPER clipper) {
    if (clipper) clipper->AddRef();
    if (clipper_) clipper_->Release();
    clipper_ = clipper;
    return DD_OK;
}

HRESULT Surface::GetColorKey(DWORD flags, LPDDCOLORKEY key) {
    if (!key) return DDERR_INVALIDPARAMS;
    if (!(flags & DDCKEY_SRCBLT) || !hasSrcKey_) return DDERR_NOCOLORKEY;
    *key = srcKey_;
    return DD_OK;
}

HRESULT Surface::SetColorKey(DWORD flags, LPDDCOLORKEY key) {
    if (!(flags & DDCKEY_SRCBLT)) return DD_OK;
    hasSrcKey_ = key != nullptr;
    if (key) srcKey_ = *key;
    dirty_ = true;
    return DD_OK;
}

HRESULT Surface::GetDDInterface(LPVOID* out) {
    if (!out) return DDERR_INVALIDPARAMS;
    return CreateDirectDraw(out) == DD_OK ? DD_OK : DDERR_GENERIC;
}

HRESULT Surface::GetUniquenessValue(LPDWORD v) {
    if (!v) return DDERR_INVALIDPARAMS;
    *v = uniqueness_;
    return DD_OK;
}

HRESULT Surface::ChangeUniquenessValue() {
    ++uniqueness_;
    return DD_OK;
}

gfx::TextureId Surface::GpuTexture() {
    if (kind_ != SurfKind::Texture && kind_ != SurfKind::Plain) return 0;
    gfx::Backend* be = g_display.backend;
    if (!be) return 0;
    if (pixels_.empty()) AllocPixels();
    int w = (int)desc_.dwWidth, h = (int)desc_.dwHeight;
    if (gpuTex_ && gpuGeneration_ != be->Generation()) gpuTex_ = 0;   // the renderer was replaced: its textures went with it
    if (!gpuTex_) {
        gpuTex_ = be->CreateTexture(w, h);
        gpuGeneration_ = be->Generation();
        dirty_ = true;
    }
    if (dirty_ && gpuTex_) {
        convert_.resize((size_t)w * h);
        for (int y = 0; y < h; ++y)
            ConvertRowToBGRA(desc_.ddpfPixelFormat, pixels_.data() + (size_t)y * pitch_, &convert_[(size_t)y * w], w, hasSrcKey_,
                             srcKey_.dwColorSpaceLowValue);
        be->UpdateTexture(gpuTex_, convert_.data(), w * 4);
        dirty_ = false;
    }
    return gpuTex_;
}

// ---- IDirect3DTexture2 ------------------------------------------------------------------------
HRESULT Surface::Tex2::GetHandle(LPDIRECT3DDEVICE2, LPD3DTEXTUREHANDLE h) {
    if (!h) return DDERR_INVALIDPARAMS;
    *h = (D3DTEXTUREHANDLE)(DWORD_PTR)owner;   // only meaningful to our own device (legacy TEXTUREHANDLE render state)
    return D3D_OK;
}

// The game fills a system-memory texture and loads it into the one it draws with.
HRESULT Surface::Tex2::Load(LPDIRECT3DTEXTURE2 srcTex) {
    Surface* src = FromTexture(srcTex);
    Surface* dst = owner;
    if (!src) return DDERR_INVALIDPARAMS;
    if (src == dst) return D3D_OK;
    if (src->pixels_.empty()) src->AllocPixels();
    if (dst->pixels_.empty()) dst->AllocPixels();
    dst->hasSrcKey_ = src->hasSrcKey_;
    dst->srcKey_ = src->srcKey_;
    if (src->desc_.dwWidth == dst->desc_.dwWidth && src->desc_.dwHeight == dst->desc_.dwHeight && src->pitch_ == dst->pitch_ &&
        memcmp(&src->desc_.ddpfPixelFormat, &dst->desc_.ddpfPixelFormat, sizeof(DDPIXELFORMAT)) == 0) {
        memcpy(dst->pixels_.data(), src->pixels_.data(), dst->pixels_.size());
        dst->dirty_ = true;
        ++dst->uniqueness_;
        return D3D_OK;
    }
    return dst->CopyFrom(dst->FullRect(), src, src->FullRect(), false);
}

}  // namespace hw::dd
