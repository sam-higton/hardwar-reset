#include "trace/trace.h"
#include "trace/probe.h"

#include <windows.h>
#include <ddraw.h>
#include <d3d.h>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include "common/png.h"
#include "runtime.h"

namespace hw::trace {

// ---------------------------------------------------------------------------------------------
// Interface tables (method names in vtable order, generated from the SDK headers)
// ---------------------------------------------------------------------------------------------
struct IfaceInfo {
    const char* name;
    int count;
    const char* const* methods;
    const IID* iid;
};

#define IFACE_BEGIN(n, c) static const char* const s_methods_##n[] = {
#define IFACE_METHOD(m) #m,
#define IFACE_END() };
#include "trace/iface_names.inc"
#undef IFACE_BEGIN
#undef IFACE_METHOD
#undef IFACE_END

#define IF(n) {#n, (int)(sizeof(s_methods_##n) / sizeof(s_methods_##n[0])), s_methods_##n, &IID_##n}
static const IfaceInfo s_ifaces[] = {
    IF(IDirectDraw), IF(IDirectDraw2), IF(IDirectDraw4), IF(IDirectDraw7),
    IF(IDirectDrawSurface), IF(IDirectDrawSurface2), IF(IDirectDrawSurface3), IF(IDirectDrawSurface4), IF(IDirectDrawSurface7),
    IF(IDirectDrawPalette), IF(IDirectDrawClipper), IF(IDirectDrawGammaControl), IF(IDirectDrawColorControl),
    IF(IDirect3D), IF(IDirect3D2), IF(IDirect3D3), IF(IDirect3D7),
    IF(IDirect3DDevice), IF(IDirect3DDevice2), IF(IDirect3DDevice3), IF(IDirect3DDevice7),
    IF(IDirect3DExecuteBuffer), IF(IDirect3DLight),
    IF(IDirect3DMaterial), IF(IDirect3DMaterial2), IF(IDirect3DMaterial3),
    IF(IDirect3DTexture), IF(IDirect3DTexture2),
    IF(IDirect3DViewport), IF(IDirect3DViewport2), IF(IDirect3DViewport3),
    IF(IDirect3DVertexBuffer), IF(IDirect3DVertexBuffer7),
};
#undef IF

static const IfaceInfo* FindIface(const char* name) {
    for (auto& i : s_ifaces)
        if (strcmp(i.name, name) == 0) return &i;
    return nullptr;
}

static const IfaceInfo* FindIfaceByIID(REFIID riid) {
    for (auto& i : s_ifaces)
        if (*i.iid == riid) return &i;
    // the first-generation device interface is obtained by asking a surface for a device GUID
    if (riid == IID_IDirect3DHALDevice || riid == IID_IDirect3DRGBDevice || riid == IID_IDirect3DRampDevice ||
        riid == IID_IDirect3DMMXDevice || riid == IID_IDirect3DRefDevice)
        return FindIface("IDirect3DDevice");
    return nullptr;
}

enum Family { F_OTHER, F_DD, F_DDS, F_D3D, F_DEV, F_VP, F_MAT, F_TEX, F_PAL, F_CLIP, F_LIGHT, F_VB };

static Family FamilyOf(const char* n, int& version) {
    size_t len = strlen(n);
    version = (len && n[len - 1] >= '0' && n[len - 1] <= '9') ? n[len - 1] - '0' : 1;
    if (!strncmp(n, "IDirectDrawSurface", 18)) return F_DDS;
    if (!strncmp(n, "IDirectDrawPalette", 18)) return F_PAL;
    if (!strncmp(n, "IDirectDrawClipper", 18)) return F_CLIP;
    if (!strncmp(n, "IDirectDrawGamma", 16) || !strncmp(n, "IDirectDrawColor", 16)) return F_OTHER;
    if (!strncmp(n, "IDirectDraw", 11)) return F_DD;
    if (!strncmp(n, "IDirect3DDevice", 15)) return F_DEV;
    if (!strncmp(n, "IDirect3DViewport", 17)) return F_VP;
    if (!strncmp(n, "IDirect3DMaterial", 17)) return F_MAT;
    if (!strncmp(n, "IDirect3DTexture", 16)) return F_TEX;
    if (!strncmp(n, "IDirect3DLight", 14)) return F_LIGHT;
    if (!strncmp(n, "IDirect3DVertexBuffer", 21)) return F_VB;
    if (!strncmp(n, "IDirect3DExecuteBuffer", 22)) return F_OTHER;
    if (!strncmp(n, "IDirect3D", 9)) return F_D3D;
    return F_OTHER;
}

// ---------------------------------------------------------------------------------------------
// Vtable records and thunks
// ---------------------------------------------------------------------------------------------
static const int kMaxMethods = 64;

struct VtRecord {
    const IfaceInfo* info;
    Family family;
    int version;
    void** vtable;
    void* orig[kMaxMethods];
    unsigned long long gameCalls[kMaxMethods];
    unsigned long long innerCalls[kMaxMethods];
};

static std::recursive_mutex s_mutex;
static std::unordered_map<void**, VtRecord*> s_records;
static BYTE* s_postThunk = nullptr;
static DWORD_PTR s_exeLo = 0, s_exeHi = 0;

struct Shadow {
    VtRecord* rec;
    int idx;
    void* ret;
    void* self;
    DWORD args[8];
    bool fromGame;
    char detail[240];
};
static thread_local Shadow t_shadow[96];
static thread_local int t_depth = 0;
static thread_local int t_internal = 0;   // >0 while the tracer itself calls into DirectDraw

static void __cdecl PreCall(VtRecord* rec, int idx, DWORD* stack);
static void* __cdecl PostCall(HRESULT hr);

static int MethodIndex(const IfaceInfo* info, const char* name) {
    for (int i = 0; i < info->count; ++i)
        if (strcmp(info->methods[i], name) == 0) return i;
    return -1;
}

static BYTE* EmitThunk(BYTE* p, VtRecord* rec, int idx) {
    *p++ = 0x60;                                                        // pushad
    *p++ = 0x9C;                                                        // pushfd
    *p++ = 0x8D; *p++ = 0x44; *p++ = 0x24; *p++ = 0x24;                 // lea eax,[esp+24h]   (esp at entry)
    *p++ = 0x50;                                                        // push eax
    *p++ = 0x68; *(DWORD*)p = (DWORD)idx; p += 4;                       // push idx
    *p++ = 0x68; *(DWORD*)p = (DWORD)(DWORD_PTR)rec; p += 4;            // push rec
    *p++ = 0xE8; *(DWORD*)p = (DWORD)((BYTE*)&PreCall - (p + 4)); p += 4;   // call PreCall
    *p++ = 0x83; *p++ = 0xC4; *p++ = 0x0C;                              // add esp,12
    *p++ = 0x9D;                                                        // popfd
    *p++ = 0x61;                                                        // popad
    *p++ = 0xFF; *p++ = 0x25; *(DWORD*)p = (DWORD)(DWORD_PTR)&rec->orig[idx]; p += 4;   // jmp [orig]
    return p;
}

static void EnsurePostThunk() {
    if (s_postThunk) return;
    BYTE* p = (BYTE*)VirtualAlloc(nullptr, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    s_postThunk = p;
    *p++ = 0x83; *p++ = 0xEC; *p++ = 0x04;                              // sub esp,4          (slot for the real return address)
    *p++ = 0x60;                                                        // pushad
    *p++ = 0x9C;                                                        // pushfd
    *p++ = 0x50;                                                        // push eax           (result)
    *p++ = 0xE8; *(DWORD*)p = (DWORD)((BYTE*)&PostCall - (p + 4)); p += 4;  // call PostCall     -> eax = real return address
    *p++ = 0x83; *p++ = 0xC4; *p++ = 0x04;                              // add esp,4
    *p++ = 0x89; *p++ = 0x44; *p++ = 0x24; *p++ = 0x24;                 // mov [esp+24h],eax
    *p++ = 0x9D;                                                        // popfd
    *p++ = 0x61;                                                        // popad              (restores the result in eax)
    *p++ = 0xC3;                                                        // ret
}

static VtRecord* HookObject(void* obj, const IfaceInfo* info) {
    if (!obj || !info) return nullptr;
    std::lock_guard<std::recursive_mutex> lock(s_mutex);
    void** vt = *(void***)obj;
    auto it = s_records.find(vt);
    if (it != s_records.end()) return it->second;
    EnsurePostThunk();
    auto* rec = new VtRecord();
    memset(rec, 0, sizeof(*rec));
    rec->info = info;
    rec->family = FamilyOf(info->name, rec->version);
    rec->vtable = vt;
    int n = info->count < kMaxMethods ? info->count : kMaxMethods;
    BYTE* code = (BYTE*)VirtualAlloc(nullptr, (size_t)n * 40, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    DWORD old;
    if (!code || !VirtualProtect(vt, n * sizeof(void*), PAGE_READWRITE, &old)) {
        LOGE("trace: cannot hook %s vtable %p", info->name, (void*)vt);
        delete rec;
        return nullptr;
    }
    for (int i = 0; i < n; ++i) {
        rec->orig[i] = vt[i];
        EmitThunk(code + i * 40, rec, i);
    }
    for (int i = 0; i < n; ++i) vt[i] = code + i * 40;
    VirtualProtect(vt, n * sizeof(void*), old, &old);
    FlushInstructionCache(GetCurrentProcess(), code, (size_t)n * 40);
    s_records[vt] = rec;
    LOGI("trace: hooked %s (vtable %p, %d methods)", info->name, (void*)vt, n);
    return rec;
}

static VtRecord* RecordOf(void* obj) {
    if (!obj) return nullptr;
    auto it = s_records.find(*(void***)obj);
    return it == s_records.end() ? nullptr : it->second;
}

// ---------------------------------------------------------------------------------------------
// Formatting helpers
// ---------------------------------------------------------------------------------------------
static void Appendf(char* buf, size_t cap, const char* fmt, ...) {
    size_t len = strlen(buf);
    if (len + 1 >= cap) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf + len, cap - len, fmt, ap);
    va_end(ap);
}

static std::string FormatPixelFormat(const DDPIXELFORMAT& pf) {
    char b[96];
    if (pf.dwFlags & DDPF_ZBUFFER) {
        snprintf(b, sizeof(b), "Z%u", (unsigned)pf.dwZBufferBitDepth);
    } else if (pf.dwFlags & DDPF_PALETTEINDEXED8) {
        snprintf(b, sizeof(b), "P8");
    } else if (pf.dwFlags & DDPF_FOURCC) {
        snprintf(b, sizeof(b), "FOURCC:%.4s", (const char*)&pf.dwFourCC);
    } else if (pf.dwFlags & DDPF_RGB) {
        snprintf(b, sizeof(b), "RGB%u(%X/%X/%X/%X)", (unsigned)pf.dwRGBBitCount, (unsigned)pf.dwRBitMask, (unsigned)pf.dwGBitMask,
                 (unsigned)pf.dwBBitMask, (pf.dwFlags & DDPF_ALPHAPIXELS) ? (unsigned)pf.dwRGBAlphaBitMask : 0u);
    } else {
        snprintf(b, sizeof(b), "pf(flags=%X bits=%u)", (unsigned)pf.dwFlags, (unsigned)pf.dwRGBBitCount);
    }
    return b;
}

static std::string FormatCaps(DWORD c) {
    std::string s;
    auto add = [&](DWORD bit, const char* n) {
        if (c & bit) {
            if (!s.empty()) s += '|';
            s += n;
        }
    };
    add(DDSCAPS_PRIMARYSURFACE, "PRIMARY");
    add(DDSCAPS_BACKBUFFER, "BACK");
    add(DDSCAPS_FRONTBUFFER, "FRONT");
    add(DDSCAPS_FLIP, "FLIP");
    add(DDSCAPS_COMPLEX, "COMPLEX");
    add(DDSCAPS_3DDEVICE, "3DDEVICE");
    add(DDSCAPS_ZBUFFER, "ZBUFFER");
    add(DDSCAPS_TEXTURE, "TEXTURE");
    add(DDSCAPS_MIPMAP, "MIPMAP");
    add(DDSCAPS_OFFSCREENPLAIN, "OFFSCREEN");
    add(DDSCAPS_SYSTEMMEMORY, "SYSMEM");
    add(DDSCAPS_VIDEOMEMORY, "VIDMEM");
    add(DDSCAPS_LOCALVIDMEM, "LOCALVID");
    add(DDSCAPS_NONLOCALVIDMEM, "NONLOCALVID");
    add(DDSCAPS_ALLOCONLOAD, "ALLOCONLOAD");
    add(DDSCAPS_OVERLAY, "OVERLAY");
    add(DDSCAPS_PALETTE, "PALETTE");
    add(DDSCAPS_WRITEONLY, "WRITEONLY");
    add(DDSCAPS_MODEX, "MODEX");
    if (s.empty()) s = "0";
    return s;
}

// Works for DDSURFACEDESC and DDSURFACEDESC2 (same leading layout; caps at different offsets).
static std::string FormatSurfaceDesc(const void* descPtr) {
    if (!descPtr) return "(null)";
    const DDSURFACEDESC2* d = (const DDSURFACEDESC2*)descPtr;
    bool v2 = d->dwSize == sizeof(DDSURFACEDESC2);
    char b[320] = "";
    DWORD caps = v2 ? d->ddsCaps.dwCaps : ((const DDSURFACEDESC*)descPtr)->ddsCaps.dwCaps;
    if (d->dwFlags & DDSD_CAPS) Appendf(b, sizeof(b), "%s ", FormatCaps(caps).c_str());
    if (v2 && (d->dwFlags & DDSD_CAPS) && d->ddsCaps.dwCaps2) Appendf(b, sizeof(b), "caps2=%X ", (unsigned)d->ddsCaps.dwCaps2);
    if (d->dwFlags & (DDSD_WIDTH | DDSD_HEIGHT)) Appendf(b, sizeof(b), "%ux%u ", (unsigned)d->dwWidth, (unsigned)d->dwHeight);
    if (d->dwFlags & DDSD_BACKBUFFERCOUNT) Appendf(b, sizeof(b), "back=%u ", (unsigned)d->dwBackBufferCount);
    if (d->dwFlags & DDSD_MIPMAPCOUNT) Appendf(b, sizeof(b), "mips=%u ", (unsigned)d->dwMipMapCount);
    if (d->dwFlags & DDSD_ZBUFFERBITDEPTH) Appendf(b, sizeof(b), "zbits=%u ", (unsigned)d->dwMipMapCount);
    if (d->dwFlags & DDSD_PIXELFORMAT) {
        const DDPIXELFORMAT& pf = v2 ? d->ddpfPixelFormat : ((const DDSURFACEDESC*)descPtr)->ddpfPixelFormat;
        Appendf(b, sizeof(b), "%s ", FormatPixelFormat(pf).c_str());
    }
    if (d->dwFlags & DDSD_CKSRCBLT) Appendf(b, sizeof(b), "ckey=%X ", (unsigned)d->ddckCKSrcBlt.dwColorSpaceLowValue);
    Appendf(b, sizeof(b), "[flags=%X]", (unsigned)d->dwFlags);
    return b;
}

static std::string GuidName(const GUID* g) {
    if (!g) return "(null)";
    for (auto& i : s_ifaces)
        if (*i.iid == *g) return i.name;
    if (*g == IID_IDirect3DHALDevice) return "HALDevice";
    if (*g == IID_IDirect3DRGBDevice) return "RGBDevice";
    if (*g == IID_IDirect3DRampDevice) return "RampDevice";
    if (*g == IID_IDirect3DMMXDevice) return "MMXDevice";
    if (*g == IID_IDirect3DRefDevice) return "RefDevice";
    if (*g == IID_IDirect3DTnLHalDevice) return "TnLHalDevice";
    if (*g == IID_IUnknown) return "IUnknown";
    char b[64];
    snprintf(b, sizeof(b), "{%08lX-%04X-%04X-%02X%02X...}", g->Data1, g->Data2, g->Data3, g->Data4[0], g->Data4[1]);
    return b;
}

static const char* RenderStateName(DWORD s) {
    static const char* names[] = {
        "0", "TEXTUREHANDLE", "ANTIALIAS", "TEXTUREADDRESS", "TEXTUREPERSPECTIVE", "WRAPU", "WRAPV", "ZENABLE", "FILLMODE",
        "SHADEMODE", "LINEPATTERN", "MONOENABLE", "ROP2", "PLANEMASK", "ZWRITEENABLE", "ALPHATESTENABLE", "LASTPIXEL",
        "TEXTUREMAG", "TEXTUREMIN", "SRCBLEND", "DESTBLEND", "TEXTUREMAPBLEND", "CULLMODE", "ZFUNC", "ALPHAREF", "ALPHAFUNC",
        "DITHERENABLE", "ALPHABLENDENABLE", "FOGENABLE", "SPECULARENABLE", "ZVISIBLE", "SUBPIXEL", "SUBPIXELX", "STIPPLEDALPHA",
        "FOGCOLOR", "FOGTABLEMODE", "FOGSTART", "FOGEND", "FOGDENSITY", "STIPPLEENABLE", "EDGEANTIALIAS", "COLORKEYENABLE",
        "42", "BORDERCOLOR", "TEXTUREADDRESSU", "TEXTUREADDRESSV", "MIPMAPLODBIAS", "ZBIAS", "RANGEFOGENABLE", "ANISOTROPY",
        "FLUSHBATCH", "TRANSLUCENTSORTINDEPENDENT", "STENCILENABLE", "STENCILFAIL", "STENCILZFAIL", "STENCILPASS", "STENCILFUNC",
        "STENCILREF", "STENCILMASK", "STENCILWRITEMASK", "TEXTUREFACTOR"};
    if (s < sizeof(names) / sizeof(names[0])) return names[s];
    switch (s) {
        case 128: return "WRAP0";
        case 129: return "WRAP1";
        case 136: return "CLIPPING";
        case 137: return "LIGHTING";
        case 138: return "EXTENTS";
        case 139: return "AMBIENT";
        case 140: return "FOGVERTEXMODE";
        case 141: return "COLORVERTEX";
        case 142: return "LOCALVIEWER";
        case 143: return "NORMALIZENORMALS";
        case 144: return "COLORKEYBLENDENABLE";
    }
    return "?";
}

static const char* StageStateName(DWORD s) {
    static const char* names[] = {"0", "COLOROP", "COLORARG1", "COLORARG2", "ALPHAOP", "ALPHAARG1", "ALPHAARG2", "BUMPENVMAT00",
                                  "BUMPENVMAT01", "BUMPENVMAT10", "BUMPENVMAT11", "TEXCOORDINDEX", "ADDRESS", "ADDRESSU",
                                  "ADDRESSV", "BORDERCOLOR", "MAGFILTER", "MINFILTER", "MIPFILTER", "MIPMAPLODBIAS",
                                  "MAXMIPLEVEL", "MAXANISOTROPY", "BUMPENVLSCALE", "BUMPENVLOFFSET", "TEXTURETRANSFORMFLAGS"};
    return s < sizeof(names) / sizeof(names[0]) ? names[s] : "?";
}

static const char* PrimName(DWORD p) {
    static const char* names[] = {"0", "POINTLIST", "LINELIST", "LINESTRIP", "TRIANGLELIST", "TRIANGLESTRIP", "TRIANGLEFAN"};
    return p < 7 ? names[p] : "?";
}

// ---------------------------------------------------------------------------------------------
// Surface descriptions (cached by pointer)
// ---------------------------------------------------------------------------------------------
struct SurfInfo {
    std::string text;
    DWORD caps = 0;
    DWORD width = 0, height = 0;
};
static std::unordered_map<void*, SurfInfo> s_surfaces;

static SurfInfo& SurfaceInfo(void* surf) {
    static SurfInfo none{"(null)"};
    if (!surf) return none;
    auto it = s_surfaces.find(surf);
    if (it != s_surfaces.end()) return it->second;
    SurfInfo info;
    info.text = "(unknown surface)";
    VtRecord* rec = RecordOf(surf);
    if (rec && rec->family == F_DDS) {
        int idx = MethodIndex(rec->info, "GetSurfaceDesc");
        if (idx >= 0) {
            DDSURFACEDESC2 d;
            memset(&d, 0, sizeof(d));
            d.dwSize = rec->version >= 4 ? sizeof(DDSURFACEDESC2) : sizeof(DDSURFACEDESC);
            ++t_internal;
            HRESULT hr = ((HRESULT(__stdcall*)(void*, void*))rec->orig[idx])(surf, &d);
            --t_internal;
            if (SUCCEEDED(hr)) {
                info.text = FormatSurfaceDesc(&d);
                info.caps = rec->version >= 4 ? d.ddsCaps.dwCaps : ((DDSURFACEDESC*)&d)->ddsCaps.dwCaps;
                info.width = d.dwWidth;
                info.height = d.dwHeight;
            }
        }
    }
    return s_surfaces[surf] = info;
}

static const char* SurfClass(DWORD caps) {
    if (caps & DDSCAPS_PRIMARYSURFACE) return "primary";
    if (caps & DDSCAPS_BACKBUFFER) return "back";
    if (caps & DDSCAPS_ZBUFFER) return "zbuffer";
    if (caps & DDSCAPS_TEXTURE) return "texture";
    if (caps & DDSCAPS_3DDEVICE) return "target";
    return "offscreen";
}

// ---------------------------------------------------------------------------------------------
// Statistics
// ---------------------------------------------------------------------------------------------
struct Hist {
    unsigned long long calls = 0;
    unsigned long long sum = 0;   // method-specific quantity (vertices, pixels...)
    unsigned firstFrame = 0;
};
static std::map<std::string, Hist> s_hist;
static std::map<DWORD, std::set<DWORD>> s_rsValues;                    // render state -> distinct values (capped)
static std::map<unsigned long long, std::set<DWORD>> s_tssValues;      // (stage<<32|type) -> distinct values (capped)
static std::map<DWORD, int> s_vertexDumps;                             // fvf -> how many draws were dumped

struct FrameStats {
    unsigned draws = 0, verts = 0, locksPrimary = 0, locksBack = 0, locksTexture = 0, locksOther = 0;
    unsigned blts = 0, bltFasts = 0, clears = 0, scenes = 0, states = 0;
};
static FrameStats s_fs;
static unsigned s_frame = 0;
static int s_verboseFrames = 0;
static DWORD s_lastSummaryTick = 0;

// Copy of the frame surface taken when the game locks it in a fully logged frame, to see what it writes.
static std::vector<DWORD> s_lockSnap;
static const BYTE* s_lockPtr = nullptr;
static LONG s_lockPitch = 0;
static DWORD s_lockW = 0, s_lockH = 0;

static void AddHist(const std::string& key, unsigned long long sum = 0) {
    Hist& h = s_hist[key];
    if (!h.calls) h.firstFrame = s_frame;
    ++h.calls;
    h.sum += sum;
}

static int VerboseFramesSetting() {
    static int v = -1;
    if (v < 0) v = g_rt.ini.GetInt(L"debug", L"trace_frames", 2);
    return v;
}

// ---------------------------------------------------------------------------------------------
// Surface dump (frame capture)
// ---------------------------------------------------------------------------------------------
static int MaskShift(DWORD mask) {
    int s = 0;
    if (!mask) return 0;
    while (!(mask & 1)) {
        mask >>= 1;
        ++s;
    }
    return s;
}
static int MaskBits(DWORD mask) {
    int n = 0;
    while (mask) {
        n += mask & 1;
        mask >>= 1;
    }
    return n;
}
static inline BYTE Expand(DWORD v, int bits) {
    if (bits <= 0) return 0;
    if (bits >= 8) return (BYTE)(v >> (bits - 8));
    return (BYTE)((v * 255u) / ((1u << bits) - 1));
}

static bool DumpSurface(void* surf, const std::wstring& name) {
    VtRecord* rec = RecordOf(surf);
    if (!rec || rec->family != F_DDS) return false;
    int iLock = MethodIndex(rec->info, "Lock"), iUnlock = MethodIndex(rec->info, "Unlock");
    if (iLock < 0 || iUnlock < 0) return false;
    DDSURFACEDESC2 d;
    memset(&d, 0, sizeof(d));
    d.dwSize = rec->version >= 4 ? sizeof(DDSURFACEDESC2) : sizeof(DDSURFACEDESC);
    ++t_internal;
    HRESULT hr = ((HRESULT(__stdcall*)(void*, RECT*, void*, DWORD, HANDLE))rec->orig[iLock])(surf, nullptr, &d,
                                                                                           DDLOCK_WAIT | DDLOCK_READONLY, nullptr);
    bool ok = false;
    if (SUCCEEDED(hr)) {
        const DDPIXELFORMAT& pf = rec->version >= 4 ? d.ddpfPixelFormat : ((DDSURFACEDESC*)&d)->ddpfPixelFormat;
        int w = (int)d.dwWidth, h = (int)d.dwHeight, bpp = (int)pf.dwRGBBitCount;
        if (w > 0 && h > 0 && d.lpSurface && (bpp == 16 || bpp == 24 || bpp == 32)) {
            std::vector<DWORD> out((size_t)w * h);
            int rs = MaskShift(pf.dwRBitMask), gs = MaskShift(pf.dwGBitMask), bs = MaskShift(pf.dwBBitMask);
            int rb = MaskBits(pf.dwRBitMask), gb = MaskBits(pf.dwGBitMask), bb = MaskBits(pf.dwBBitMask);
            for (int y = 0; y < h; ++y) {
                const BYTE* row = (const BYTE*)d.lpSurface + (size_t)y * d.lPitch;
                for (int x = 0; x < w; ++x) {
                    DWORD v = bpp == 16 ? *(const WORD*)(row + x * 2)
                              : bpp == 32 ? *(const DWORD*)(row + x * 4)
                                          : (DWORD)(row[x * 3] | (row[x * 3 + 1] << 8) | (row[x * 3 + 2] << 16));
                    BYTE r = Expand((v & pf.dwRBitMask) >> rs, rb), g = Expand((v & pf.dwGBitMask) >> gs, gb),
                         b = Expand((v & pf.dwBBitMask) >> bs, bb);
                    out[(size_t)y * w + x] = 0xFF000000u | (r << 16) | (g << 8) | b;
                }
            }
            int maxDim = g_rt.ini.GetInt(L"debug", L"capture_max", 1600);
            std::wstring path = CapturePath(name);
            ok = SavePngBGRA(path.c_str(), w, h, out.data(), w * 4, maxDim);
            LOGI("trace: captured %dx%d %dbpp surface to %s (%s)", w, h, bpp, Narrow(path).c_str(), ok ? "ok" : "FAILED");
        }
        ((HRESULT(__stdcall*)(void*, void*))rec->orig[iUnlock])(surf, nullptr);
    } else {
        LOGE("trace: capture lock failed %08X", (unsigned)hr);
    }
    --t_internal;
    return ok;
}

// ---------------------------------------------------------------------------------------------
// Vertex dumps
// ---------------------------------------------------------------------------------------------
static int FvfSize(DWORD fvf) {
    int size = 0;
    switch (fvf & D3DFVF_POSITION_MASK) {
        case D3DFVF_XYZ: size = 12; break;
        case D3DFVF_XYZRHW: size = 16; break;
        case D3DFVF_XYZB1: size = 16; break;
        default: size = 12; break;
    }
    if (fvf & D3DFVF_NORMAL) size += 12;
    if (fvf & D3DFVF_RESERVED1) size += 4;
    if (fvf & D3DFVF_DIFFUSE) size += 4;
    if (fvf & D3DFVF_SPECULAR) size += 4;
    size += 8 * (int)((fvf & D3DFVF_TEXCOUNT_MASK) >> D3DFVF_TEXCOUNT_SHIFT);
    return size;
}

static void DumpVertices(DWORD fvf, const void* verts, DWORD count, int maxVerts) {
    if (!verts) return;
    int size = FvfSize(fvf);
    for (DWORD i = 0; i < count && (int)i < maxVerts; ++i) {
        const BYTE* p = (const BYTE*)verts + (size_t)i * size;
        char b[320] = "";
        const float* f = (const float*)p;
        if ((fvf & D3DFVF_POSITION_MASK) == D3DFVF_XYZRHW) {
            Appendf(b, sizeof(b), "xyzrhw=(%.2f, %.2f, %.5f, %.6f)", f[0], f[1], f[2], f[3]);
            p += 16;
        } else {
            Appendf(b, sizeof(b), "xyz=(%.3f, %.3f, %.3f)", f[0], f[1], f[2]);
            p += 12;
        }
        if (fvf & D3DFVF_NORMAL) {
            f = (const float*)p;
            Appendf(b, sizeof(b), " n=(%.2f,%.2f,%.2f)", f[0], f[1], f[2]);
            p += 12;
        }
        if (fvf & D3DFVF_RESERVED1) p += 4;
        if (fvf & D3DFVF_DIFFUSE) {
            Appendf(b, sizeof(b), " diff=%08X", (unsigned)*(const DWORD*)p);
            p += 4;
        }
        if (fvf & D3DFVF_SPECULAR) {
            Appendf(b, sizeof(b), " spec=%08X", (unsigned)*(const DWORD*)p);
            p += 4;
        }
        int tc = (int)((fvf & D3DFVF_TEXCOUNT_MASK) >> D3DFVF_TEXCOUNT_SHIFT);
        for (int t = 0; t < tc; ++t) {
            f = (const float*)p;
            Appendf(b, sizeof(b), " uv%d=(%.4f,%.4f)", t, f[0], f[1]);
            p += 8;
        }
        LOGI("trace:      v%u %s", (unsigned)i, b);
    }
}

static DWORD VertexTypeToFvf(DWORD vt) {
    switch (vt) {
        case D3DVT_VERTEX: return D3DFVF_VERTEX;
        case D3DVT_LVERTEX: return D3DFVF_LVERTEX;
        case D3DVT_TLVERTEX: return D3DFVF_TLVERTEX;
    }
    return vt;
}

// ---------------------------------------------------------------------------------------------
// Presentation bookkeeping
// ---------------------------------------------------------------------------------------------
static void OnPresent(void* frameSurface) {
    std::wstring cap;
    bool captured = false;
    if (frameSurface && TakeCaptureRequest(cap)) {
        captured = DumpSurface(frameSurface, cap);
        s_verboseFrames = 2;   // log the following frame in full so it can be matched with the capture (2: this present counts one down)
    }
    if (s_frame < 4 || s_frame % 300 == 0 || s_verboseFrames == 1 || captured) {
        LOGI("trace: frame %u: draws=%u verts=%u locks(primary=%u back=%u tex=%u other=%u) blt=%u bltfast=%u clears=%u scenes=%u states=%u",
             s_frame, s_fs.draws, s_fs.verts, s_fs.locksPrimary, s_fs.locksBack, s_fs.locksTexture, s_fs.locksOther, s_fs.blts,
             s_fs.bltFasts, s_fs.clears, s_fs.scenes, s_fs.states);
    }
    g_rt.lastFrameHadScene = s_fs.scenes > 0 ? 1 : 0;
    InterlockedIncrement(&g_rt.framesPresented);
    s_fs = FrameStats();
    ++s_frame;
    if (s_verboseFrames > 0) --s_verboseFrames;
    DWORD now = GetTickCount();
    if (now - s_lastSummaryTick > 3000) {
        s_lastSummaryTick = now;
        WriteSummary();
    }
}

// ---------------------------------------------------------------------------------------------
// Pre-call decoding
// ---------------------------------------------------------------------------------------------
static void DecodePre(Shadow& s) {
    VtRecord* rec = s.rec;
    const char* m = rec->info->methods[s.idx];
    const DWORD* a = s.args;
    char* d = s.detail;
    const size_t cap = sizeof(s.detail);
    d[0] = 0;
    switch (rec->family) {
        case F_DD:
            if (!strcmp(m, "SetCooperativeLevel")) {
                Appendf(d, cap, "hwnd=%p flags=%X%s%s%s", (void*)(DWORD_PTR)a[0], (unsigned)a[1], (a[1] & DDSCL_FULLSCREEN) ? " FULLSCREEN" : "",
                        (a[1] & DDSCL_EXCLUSIVE) ? " EXCLUSIVE" : "", (a[1] & DDSCL_NORMAL) ? " NORMAL" : "");
            } else if (!strcmp(m, "SetDisplayMode")) {
                if (rec->version >= 2) Appendf(d, cap, "%ux%u %ubpp refresh=%u flags=%X", (unsigned)a[0], (unsigned)a[1], (unsigned)a[2], (unsigned)a[3], (unsigned)a[4]);
                else Appendf(d, cap, "%ux%u %ubpp", (unsigned)a[0], (unsigned)a[1], (unsigned)a[2]);
                s_verboseFrames = VerboseFramesSetting();
            } else if (!strcmp(m, "CreateSurface")) {
                Appendf(d, cap, "%s", FormatSurfaceDesc((const void*)(DWORD_PTR)a[0]).c_str());
            } else if (!strcmp(m, "EnumDisplayModes")) {
                Appendf(d, cap, "flags=%X filter=%s", (unsigned)a[0], a[1] ? FormatSurfaceDesc((const void*)(DWORD_PTR)a[1]).c_str() : "none");
            } else if (!strcmp(m, "GetAvailableVidMem")) {
                const DDSCAPS2* c = (const DDSCAPS2*)(DWORD_PTR)a[0];
                if (c) Appendf(d, cap, "caps=%s", FormatCaps(c->dwCaps).c_str());
            } else if (!strcmp(m, "CreatePalette")) {
                Appendf(d, cap, "flags=%X", (unsigned)a[0]);
            }
            break;

        case F_DDS: {
            SurfInfo& self = SurfaceInfo(s.self);
            if (!strcmp(m, "Lock")) {
                const RECT* r = (const RECT*)(DWORD_PTR)a[0];
                Appendf(d, cap, "%s {%s} flags=%X", SurfClass(self.caps), self.text.c_str(), (unsigned)a[2]);
                if (r) Appendf(d, cap, " rect");
                const char* c = SurfClass(self.caps);
                if (!strcmp(c, "primary")) ++s_fs.locksPrimary;
                else if (!strcmp(c, "back") || !strcmp(c, "target")) ++s_fs.locksBack;
                else if (!strcmp(c, "texture")) ++s_fs.locksTexture;
                else ++s_fs.locksOther;
            } else if (!strcmp(m, "Blt")) {
                SurfInfo& src = SurfaceInfo((void*)(DWORD_PTR)a[1]);
                const RECT* dr = (const RECT*)(DWORD_PTR)a[0];
                const RECT* sr = (const RECT*)(DWORD_PTR)a[2];
                const DDBLTFX* fx = (const DDBLTFX*)(DWORD_PTR)a[4];
                Appendf(d, cap, "dst=%s{%ux%u} src=%s{%ux%u} flags=%X", SurfClass(self.caps), (unsigned)self.width, (unsigned)self.height,
                        a[1] ? SurfClass(src.caps) : "none", (unsigned)src.width, (unsigned)src.height, (unsigned)a[3]);
                if (s_verboseFrames > 0) {
                    if (dr) Appendf(d, cap, " dr=(%ld,%ld,%ld,%ld)", dr->left, dr->top, dr->right, dr->bottom);
                    if (sr) Appendf(d, cap, " sr=(%ld,%ld,%ld,%ld)", sr->left, sr->top, sr->right, sr->bottom);
                    if (fx && (a[3] & DDBLT_COLORFILL)) Appendf(d, cap, " fill=%X", (unsigned)fx->dwFillColor);
                }
                ++s_fs.blts;
                if ((self.caps & DDSCAPS_PRIMARYSURFACE) && a[1]) OnPresent((void*)(DWORD_PTR)a[1]);
            } else if (!strcmp(m, "BltFast")) {
                SurfInfo& src = SurfaceInfo((void*)(DWORD_PTR)a[2]);
                Appendf(d, cap, "dst=%s{%ux%u} src=%s{%ux%u} trans=%X", SurfClass(self.caps), (unsigned)self.width, (unsigned)self.height,
                        SurfClass(src.caps), (unsigned)src.width, (unsigned)src.height, (unsigned)a[4]);
                if (s_verboseFrames > 0) {
                    const RECT* sr = (const RECT*)(DWORD_PTR)a[3];
                    Appendf(d, cap, " at=(%u,%u)", (unsigned)a[0], (unsigned)a[1]);
                    if (sr) Appendf(d, cap, " sr=(%ld,%ld,%ld,%ld)", sr->left, sr->top, sr->right, sr->bottom);
                }
                ++s_fs.bltFasts;
                if ((self.caps & DDSCAPS_PRIMARYSURFACE) && a[2]) OnPresent((void*)(DWORD_PTR)a[2]);
            } else if (!strcmp(m, "Flip")) {
                Appendf(d, cap, "%s flags=%X", SurfClass(self.caps), (unsigned)a[1]);
                // capture the back buffer that is about to become visible
                void* back = nullptr;
                int iGet = MethodIndex(rec->info, "GetAttachedSurface"), iRel = MethodIndex(rec->info, "Release");
                if (iGet >= 0) {
                    DDSCAPS2 caps;
                    memset(&caps, 0, sizeof(caps));
                    caps.dwCaps = DDSCAPS_BACKBUFFER;
                    ++t_internal;
                    ((HRESULT(__stdcall*)(void*, void*, void**))rec->orig[iGet])(s.self, &caps, &back);
                    --t_internal;
                }
                OnPresent(back);
                if (back && iRel >= 0) {
                    ++t_internal;
                    ((ULONG(__stdcall*)(void*))rec->orig[iRel])(back);
                    --t_internal;
                }
            } else if (!strcmp(m, "GetAttachedSurface")) {
                const DDSCAPS* c = (const DDSCAPS*)(DWORD_PTR)a[0];
                Appendf(d, cap, "of %s want=%s", SurfClass(self.caps), c ? FormatCaps(c->dwCaps).c_str() : "?");
            } else if (!strcmp(m, "AddAttachedSurface") || !strcmp(m, "DeleteAttachedSurface")) {
                void* other = (void*)(DWORD_PTR)(!strcmp(m, "AddAttachedSurface") ? a[0] : a[1]);
                Appendf(d, cap, "%s + %s {%s}", SurfClass(self.caps), SurfClass(SurfaceInfo(other).caps), SurfaceInfo(other).text.c_str());
            } else if (!strcmp(m, "SetColorKey")) {
                const DDCOLORKEY* k = (const DDCOLORKEY*)(DWORD_PTR)a[1];
                Appendf(d, cap, "%s flags=%X key=%X", SurfClass(self.caps), (unsigned)a[0], k ? (unsigned)k->dwColorSpaceLowValue : 0u);
            } else if (!strcmp(m, "Unlock") && s_lockPtr && (!strcmp(SurfClass(self.caps), "target") || !strcmp(SurfClass(self.caps), "back"))) {
                // what did the game change while it held the frame surface?
                probe::End();
                unsigned topBytes[4] = {0, 0, 0, 0}, topCount = 0;
                unsigned changed = 0, rows = 0;
                int x0 = 1 << 30, y0 = 1 << 30, x1 = -1, y1 = -1;
                for (DWORD y = 0; y < s_lockH; ++y) {
                    const DWORD* now = (const DWORD*)(s_lockPtr + (size_t)y * s_lockPitch);
                    const DWORD* was = &s_lockSnap[(size_t)y * s_lockW];
                    bool rowHit = false;
                    for (DWORD x = 0; x < s_lockW; ++x)
                        if (now[x] != was[x]) {
                            ++changed;
                            {
                                unsigned top = now[x] >> 24;
                                unsigned k = 0;
                                while (k < topCount && topBytes[k] != top) ++k;
                                if (k == topCount && topCount < 4) topBytes[topCount++] = top;
                            }
                            rowHit = true;
                            if ((int)x < x0) x0 = (int)x;
                            if ((int)x > x1) x1 = (int)x;
                            if ((int)y < y0) y0 = (int)y;
                            if ((int)y > y1) y1 = (int)y;
                        }
                    if (rowHit) ++rows;
                }
                Appendf(d, cap, "%s wrote %u px in %u rows", SurfClass(self.caps), changed, rows);
                if (changed) Appendf(d, cap, " bbox=(%d,%d)-(%d,%d)", x0, y0, x1, y1);
                for (unsigned k = 0; k < topCount; ++k) Appendf(d, cap, " top=%02X", topBytes[k]);
                s_lockPtr = nullptr;
            } else if (!strcmp(m, "Unlock") || !strcmp(m, "GetDC") || !strcmp(m, "ReleaseDC") || !strcmp(m, "IsLost") ||
                       !strcmp(m, "Restore") || !strcmp(m, "SetPalette") || !strcmp(m, "SetClipper") || !strcmp(m, "GetSurfaceDesc") ||
                       !strcmp(m, "GetPixelFormat") || !strcmp(m, "GetCaps")) {
                Appendf(d, cap, "%s", SurfClass(self.caps));
            }
            break;
        }

        case F_D3D:
            if (!strcmp(m, "CreateDevice")) {
                Appendf(d, cap, "%s on %s", GuidName((const GUID*)(DWORD_PTR)a[0]).c_str(), SurfaceInfo((void*)(DWORD_PTR)a[1]).text.c_str());
                s_verboseFrames = VerboseFramesSetting();
            } else if (!strcmp(m, "EnumZBufferFormats")) {
                Appendf(d, cap, "%s", GuidName((const GUID*)(DWORD_PTR)a[0]).c_str());
            }
            break;

        case F_DEV:
            if (!strcmp(m, "SetRenderState")) {
                ++s_fs.states;
                auto& vals = s_rsValues[a[0]];
                if (vals.size() < 10) vals.insert(a[1]);
                if (vals.size() < 10 || vals.count(a[1])) Appendf(d, cap, "%s=%X", RenderStateName(a[0]), (unsigned)a[1]);
                else Appendf(d, cap, "%s=<many>", RenderStateName(a[0]));
                if (s_verboseFrames > 0) snprintf(d, cap, "%s=%X", RenderStateName(a[0]), (unsigned)a[1]);
            } else if (!strcmp(m, "SetTextureStageState")) {
                ++s_fs.states;
                auto& vals = s_tssValues[((unsigned long long)a[0] << 32) | a[1]];
                if (vals.size() < 10) vals.insert(a[2]);
                if (vals.size() < 10 || vals.count(a[2])) Appendf(d, cap, "stage%u %s=%X", (unsigned)a[0], StageStateName(a[1]), (unsigned)a[2]);
                else Appendf(d, cap, "stage%u %s=<many>", (unsigned)a[0], StageStateName(a[1]));
            } else if (!strcmp(m, "SetLightState")) {
                Appendf(d, cap, "type=%u value=%X", (unsigned)a[0], (unsigned)a[1]);
            } else if (!strcmp(m, "SetTexture")) {
                Appendf(d, cap, "stage%u %s", (unsigned)a[0], a[1] ? "texture" : "null");
                if (s_verboseFrames > 0) Appendf(d, cap, " %p", (void*)(DWORD_PTR)a[1]);
            } else if (!strcmp(m, "SetTransform") || !strcmp(m, "MultiplyTransform")) {
                Appendf(d, cap, "type=%u", (unsigned)a[0]);
                const float* f = (const float*)(DWORD_PTR)a[1];
                if (f && s_verboseFrames > 0)
                    Appendf(d, cap, " [%.3f %.3f %.3f %.3f | %.3f %.3f %.3f %.3f | %.3f %.3f %.3f %.3f | %.3f %.3f %.3f %.3f]", f[0], f[1],
                            f[2], f[3], f[4], f[5], f[6], f[7], f[8], f[9], f[10], f[11], f[12], f[13], f[14], f[15]);
            } else if (!strcmp(m, "DrawPrimitive") || !strcmp(m, "DrawIndexedPrimitive")) {
                bool indexed = m[4] == 'I';
                DWORD fvf = rec->version >= 3 ? a[1] : VertexTypeToFvf(a[1]);
                DWORD vcount = a[3];
                DWORD flags = indexed ? a[6] : a[4];
                Appendf(d, cap, "%s fvf=%X flags=%X", PrimName(a[0]), (unsigned)fvf, (unsigned)flags);
                ++s_fs.draws;
                s_fs.verts += indexed ? a[5] : vcount;
                int& dumped = s_vertexDumps[fvf];
                if (dumped < 6 || s_verboseFrames > 0) {
                    ++dumped;
                    LOGI("trace:   %s %s verts=%u%s", m, d, (unsigned)vcount, indexed ? " (indexed)" : "");
                    DumpVertices(fvf, (const void*)(DWORD_PTR)a[2], vcount, s_verboseFrames > 0 ? 3 : 4);
                }
                if (s_verboseFrames > 0) Appendf(d, cap, " n=%u", (unsigned)(indexed ? a[5] : vcount));
            } else if (!strcmp(m, "DrawPrimitiveStrided") || !strcmp(m, "DrawIndexedPrimitiveStrided") || !strcmp(m, "DrawPrimitiveVB") ||
                       !strcmp(m, "DrawIndexedPrimitiveVB")) {
                Appendf(d, cap, "%s", PrimName(a[0]));
                ++s_fs.draws;
            } else if (!strcmp(m, "Begin") || !strcmp(m, "BeginIndexed")) {
                Appendf(d, cap, "%s fvf=%X", PrimName(a[0]), (unsigned)a[1]);
                ++s_fs.draws;
            } else if (!strcmp(m, "BeginScene")) {
                ++s_fs.scenes;
            } else if (!strcmp(m, "SetRenderTarget")) {
                Appendf(d, cap, "%s", SurfaceInfo((void*)(DWORD_PTR)a[0]).text.c_str());
            }
            break;

        case F_VP:
            if (!strcmp(m, "SetViewport")) {
                const D3DVIEWPORT* v = (const D3DVIEWPORT*)(DWORD_PTR)a[0];
                if (v) Appendf(d, cap, "x=%u y=%u w=%u h=%u scale=(%.2f,%.2f) max=(%.3f,%.3f) z=[%.3f..%.3f]", (unsigned)v->dwX, (unsigned)v->dwY,
                               (unsigned)v->dwWidth, (unsigned)v->dwHeight, v->dvScaleX, v->dvScaleY, v->dvMaxX, v->dvMaxY, v->dvMinZ, v->dvMaxZ);
            } else if (!strcmp(m, "SetViewport2")) {
                const D3DVIEWPORT2* v = (const D3DVIEWPORT2*)(DWORD_PTR)a[0];
                if (v) Appendf(d, cap, "x=%u y=%u w=%u h=%u clip=(%.3f,%.3f %.3fx%.3f) z=[%.3f..%.3f]", (unsigned)v->dwX, (unsigned)v->dwY,
                               (unsigned)v->dwWidth, (unsigned)v->dwHeight, v->dvClipX, v->dvClipY, v->dvClipWidth, v->dvClipHeight, v->dvMinZ, v->dvMaxZ);
            } else if (!strcmp(m, "Clear")) {
                Appendf(d, cap, "rects=%u flags=%X", (unsigned)a[0], (unsigned)a[2]);
                ++s_fs.clears;
            } else if (!strcmp(m, "Clear2")) {
                float z;
                memcpy(&z, &a[4], 4);
                Appendf(d, cap, "rects=%u flags=%X z=%.3f", (unsigned)a[0], (unsigned)a[2], z);
                if (s_verboseFrames > 0) {
                    const D3DRECT* r = (const D3DRECT*)(DWORD_PTR)a[1];
                    Appendf(d, cap, " color=%08X", (unsigned)a[3]);
                    if (r && a[0]) Appendf(d, cap, " r0=(%ld,%ld,%ld,%ld)", r->x1, r->y1, r->x2, r->y2);
                }
                ++s_fs.clears;
            } else if (!strcmp(m, "SetBackground")) {
                Appendf(d, cap, "handle=%X", (unsigned)a[0]);
            }
            break;

        case F_MAT:
            if (!strcmp(m, "SetMaterial")) {
                const D3DMATERIAL* mat = (const D3DMATERIAL*)(DWORD_PTR)a[0];
                if (mat && s_verboseFrames > 0)
                    Appendf(d, cap, "diffuse=(%.2f,%.2f,%.2f,%.2f) ramp=%u tex=%X", mat->diffuse.r, mat->diffuse.g, mat->diffuse.b, mat->diffuse.a,
                            (unsigned)mat->dwRampSize, (unsigned)mat->hTexture);
            }
            break;

        default:
            break;
    }
    if (!strcmp(m, "QueryInterface")) Appendf(d, cap, "%s", GuidName((const GUID*)(DWORD_PTR)a[0]).c_str());
}

// ---------------------------------------------------------------------------------------------
// Post-call processing: results, and hooking of objects handed out
// ---------------------------------------------------------------------------------------------
static void* Deref(DWORD ptrArg) {
    void** pp = (void**)(DWORD_PTR)ptrArg;
    return pp ? *pp : nullptr;
}

static const IfaceInfo* Versioned(const char* base, int version) {
    char name[48];
    if (version <= 1) snprintf(name, sizeof(name), "%s", base);
    else snprintf(name, sizeof(name), "%s%d", base, version);
    return FindIface(name);
}

// ---------------------------------------------------------------------------------------------
// Capability dumps: what the system reports to the game, written to the log as hex so that our own
// implementation can report the same structures.
// ---------------------------------------------------------------------------------------------
static void HexDump(const char* tag, const void* p, size_t n) {
    const BYTE* b = (const BYTE*)p;
    for (size_t off = 0; off < n; off += 32) {
        char line[80];
        int len = 0;
        for (size_t i = off; i < n && i < off + 32; ++i) len += snprintf(line + len, sizeof(line) - len, "%02X", b[i]);
        LOGI("hex %s %04X %s", tag, (unsigned)off, line);
    }
}

static HRESULT CALLBACK DumpDeviceCb(GUID* guid, LPSTR desc, LPSTR name, LPD3DDEVICEDESC hw, LPD3DDEVICEDESC hel, LPVOID) {
    static int n = 0;
    char tag[32];
    LOGI("enum device %d: %s name='%s' desc='%s' hwSize=%u helSize=%u", n, GuidName(guid).c_str(), name ? name : "", desc ? desc : "",
         hw ? (unsigned)hw->dwSize : 0u, hel ? (unsigned)hel->dwSize : 0u);
    snprintf(tag, sizeof(tag), "dev%d_guid", n);
    HexDump(tag, guid, sizeof(GUID));
    snprintf(tag, sizeof(tag), "dev%d_hw", n);
    if (hw) HexDump(tag, hw, hw->dwSize);
    snprintf(tag, sizeof(tag), "dev%d_hel", n);
    if (hel) HexDump(tag, hel, hel->dwSize);
    ++n;
    return D3DENUMRET_OK;
}

static HRESULT CALLBACK DumpPixelFormatCb(LPDDPIXELFORMAT pf, LPVOID ctx) {
    LOGI("enum %s: flags=%X fourcc=%X bits=%u masks=%X/%X/%X/%X", (const char*)ctx, (unsigned)pf->dwFlags, (unsigned)pf->dwFourCC,
         (unsigned)pf->dwRGBBitCount, (unsigned)pf->dwRBitMask, (unsigned)pf->dwGBitMask, (unsigned)pf->dwBBitMask,
         (unsigned)pf->dwRGBAlphaBitMask);
    return D3DENUMRET_OK;
}

static void DecodePost(Shadow& s, HRESULT hr) {
    VtRecord* rec = s.rec;
    const char* m = rec->info->methods[s.idx];
    const DWORD* a = s.args;
    char* d = s.detail;
    const size_t cap = sizeof(s.detail);
    bool ok = SUCCEEDED(hr);

    if (!strcmp(m, "QueryInterface")) {
        if (ok) {
            const IfaceInfo* info = FindIfaceByIID(*(const GUID*)(DWORD_PTR)a[0]);
            if (info) HookObject(Deref(a[1]), info);
        }
    } else if (!strcmp(m, "Release")) {
        if (rec->family == F_DDS && hr == 0) s_surfaces.erase(s.self);   // hr holds the new reference count
        return;
    } else if (rec->family == F_DD) {
        if (!strcmp(m, "CreateSurface") && ok) {
            void* surf = Deref(a[1]);
            int sv = rec->version >= 7 ? 7 : rec->version >= 4 ? 4 : 1;
            HookObject(surf, Versioned("IDirectDrawSurface", sv));
            s_surfaces.erase(surf);
            if (s_verboseFrames > 0) Appendf(d, cap, " => %p", surf);   // the address would make every histogram line distinct
        } else if (!strcmp(m, "CreatePalette") && ok) {
            HookObject(Deref(a[2]), FindIface("IDirectDrawPalette"));
        } else if (!strcmp(m, "CreateClipper") && ok) {
            HookObject(Deref(a[1]), FindIface("IDirectDrawClipper"));
        } else if (!strcmp(m, "GetAvailableVidMem") && ok) {
            DWORD* total = (DWORD*)(DWORD_PTR)a[1];
            DWORD* free = (DWORD*)(DWORD_PTR)a[2];
            static int logged = 0;   // the game asks before every texture it creates
            if (logged++ < 6) LOGI("trace:   GetAvailableVidMem %s -> total=%u free=%u", d, total ? (unsigned)*total : 0u, free ? (unsigned)*free : 0u);
        } else if (!strcmp(m, "GetDisplayMode") && ok) {
            LOGI("trace:   GetDisplayMode -> %s", FormatSurfaceDesc((const void*)(DWORD_PTR)a[0]).c_str());
        } else if (!strcmp(m, "GetCaps") && ok) {
            const DDCAPS* c = (const DDCAPS*)(DWORD_PTR)a[0];
            if (c) LOGI("trace:   GetCaps driver: caps=%X caps2=%X ckey=%X fx=%X vidTotal=%u vidFree=%u zdepths=%X", (unsigned)c->dwCaps,
                        (unsigned)c->dwCaps2, (unsigned)c->dwCKeyCaps, (unsigned)c->dwFXCaps, (unsigned)c->dwVidMemTotal,
                        (unsigned)c->dwVidMemFree, (unsigned)c->dwZBufferBitDepths);
            static bool dumped = false;
            if (!dumped) {
                dumped = true;
                const DDCAPS* hel = (const DDCAPS*)(DWORD_PTR)a[1];
                if (c) HexDump("ddcaps_drv", c, c->dwSize);
                if (hel) HexDump("ddcaps_hel", hel, hel->dwSize);
            }
        }
    } else if (rec->family == F_DDS) {
        if (!strcmp(m, "GetAttachedSurface") && ok) {
            void* surf = Deref(a[1]);
            HookObject(surf, rec->info);
            s_surfaces.erase(surf);
        } else if (!strcmp(m, "Lock") && ok) {
            const DDSURFACEDESC2* desc = (const DDSURFACEDESC2*)(DWORD_PTR)a[1];
            if (desc && s_verboseFrames > 0) Appendf(d, cap, " pitch=%ld", desc->lPitch);
            // [debug] lock_fill=1: overwrite the 3D frame with magenta when the game locks it after drawing a scene.
            // Whatever the game then draws shows on pure magenta if it only writes pixels, and as a magenta tint
            // where it blends with what was there. This decides whether our renderer must read the frame back.
            static int fill = -1;
            if (fill < 0) fill = g_rt.ini.GetInt(L"debug", L"lock_fill", 0);
            if (fill && desc && desc->lpSurface && s_fs.scenes > 0) {
                SurfInfo& self = SurfaceInfo(s.self);
                const char* c = SurfClass(self.caps);
                if ((!strcmp(c, "back") || !strcmp(c, "target")) && desc->ddpfPixelFormat.dwRGBBitCount == 32) {
                    for (DWORD y = 0; y < desc->dwHeight; ++y) {
                        DWORD* row = (DWORD*)((BYTE*)desc->lpSurface + (size_t)y * desc->lPitch);
                        for (DWORD x = 0; x < desc->dwWidth; ++x) row[x] = 0x00FF00FF;
                    }
                }
            }
            if (desc && desc->lpSurface && s_verboseFrames > 0 && desc->ddpfPixelFormat.dwRGBBitCount == 32) {
                SurfInfo& self = SurfaceInfo(s.self);
                const char* c = SurfClass(self.caps);
                if (!strcmp(c, "back") || !strcmp(c, "target")) {
                    s_lockW = desc->dwWidth;
                    s_lockH = desc->dwHeight;
                    s_lockPitch = desc->lPitch;
                    s_lockPtr = (const BYTE*)desc->lpSurface;
                    s_lockSnap.resize((size_t)s_lockW * s_lockH);
                    for (DWORD y = 0; y < s_lockH; ++y)
                        memcpy(&s_lockSnap[(size_t)y * s_lockW], s_lockPtr + (size_t)y * s_lockPitch, (size_t)s_lockW * 4);
                    static int probeOn = -1;
                    if (probeOn < 0) probeOn = g_rt.ini.GetInt(L"debug", L"lock_probe", 0);
                    if (probeOn) probe::Begin(desc->lpSurface, desc->lPitch, desc->dwWidth, desc->dwHeight, s_frame);
                }
            }
        }
    } else if (rec->family == F_D3D) {
        if (!strcmp(m, "EnumDevices") && ok) {
            ++t_internal;
            ((HRESULT(__stdcall*)(void*, LPD3DENUMDEVICESCALLBACK, LPVOID))rec->orig[s.idx])(s.self, DumpDeviceCb, nullptr);
            --t_internal;
        } else if (!strcmp(m, "EnumZBufferFormats") && ok) {
            ++t_internal;
            ((HRESULT(__stdcall*)(void*, const GUID*, LPD3DENUMPIXELFORMATSCALLBACK, LPVOID))rec->orig[s.idx])(
                s.self, (const GUID*)(DWORD_PTR)a[0], DumpPixelFormatCb, (LPVOID) "z format");
            --t_internal;
        }
        if (!strcmp(m, "CreateDevice") && ok) {
            HookObject(Deref(a[2]), Versioned("IDirect3DDevice", rec->version));
        } else if (!strcmp(m, "CreateViewport") && ok) {
            HookObject(Deref(a[0]), Versioned("IDirect3DViewport", rec->version));
        } else if (!strcmp(m, "CreateMaterial") && ok) {
            HookObject(Deref(a[0]), Versioned("IDirect3DMaterial", rec->version));
        } else if (!strcmp(m, "CreateLight") && ok) {
            HookObject(Deref(a[0]), FindIface("IDirect3DLight"));
        } else if (!strcmp(m, "CreateVertexBuffer") && ok) {
            HookObject(Deref(a[1]), Versioned("IDirect3DVertexBuffer", rec->version >= 7 ? 7 : 1));
        }
    } else if (rec->family == F_DEV) {
        if (!strcmp(m, "EnumTextureFormats") && ok) {
            ++t_internal;
            ((HRESULT(__stdcall*)(void*, LPD3DENUMPIXELFORMATSCALLBACK, LPVOID))rec->orig[s.idx])(s.self, DumpPixelFormatCb, (LPVOID) "texture format");
            --t_internal;
        }
        if (!strcmp(m, "GetCaps") && ok) {
            const D3DDEVICEDESC* h = (const D3DDEVICEDESC*)(DWORD_PTR)a[0];
            if (h && h->dwSize >= 204) {
                LOGI("trace:   device caps: size=%u flags=%X devcaps=%X renderBits=%X zBits=%X maxTex=%ux%u texCaps=%X raster=%X zcmp=%X src=%X dst=%X "
                     "alphacmp=%X shade=%X texFilter=%X texBlend=%X texAddr=%X",
                     (unsigned)h->dwSize, (unsigned)h->dwFlags, (unsigned)h->dwDevCaps, (unsigned)h->dwDeviceRenderBitDepth,
                     (unsigned)h->dwDeviceZBufferBitDepth, (unsigned)h->dwMaxTextureWidth, (unsigned)h->dwMaxTextureHeight,
                     (unsigned)h->dpcTriCaps.dwTextureCaps, (unsigned)h->dpcTriCaps.dwRasterCaps, (unsigned)h->dpcTriCaps.dwZCmpCaps,
                     (unsigned)h->dpcTriCaps.dwSrcBlendCaps, (unsigned)h->dpcTriCaps.dwDestBlendCaps, (unsigned)h->dpcTriCaps.dwAlphaCmpCaps,
                     (unsigned)h->dpcTriCaps.dwShadeCaps, (unsigned)h->dpcTriCaps.dwTextureFilterCaps, (unsigned)h->dpcTriCaps.dwTextureBlendCaps,
                     (unsigned)h->dpcTriCaps.dwTextureAddressCaps);
            }
        } else if (!strcmp(m, "GetRenderState") && ok) {
            DWORD* v = (DWORD*)(DWORD_PTR)a[1];
            Appendf(d, cap, "%s -> %X", RenderStateName(a[0]), v ? (unsigned)*v : 0u);
        }
    } else if (rec->family == F_TEX) {
        if (!strcmp(m, "GetHandle") && ok && s_verboseFrames > 0) {
            DWORD* h = (DWORD*)(DWORD_PTR)a[1];
            Appendf(d, cap, "-> %X", h ? (unsigned)*h : 0u);
        }
    }

    char key[360];
    snprintf(key, sizeof(key), "%s::%s %s%s", rec->info->name, m, d, ok ? "" : " [FAILED]");
    unsigned long long sum = 0;
    if (rec->family == F_DEV && (!strcmp(m, "DrawPrimitive") || !strcmp(m, "DrawIndexedPrimitive"))) sum = a[3];
    if (s_verboseFrames > 0) {
        if (ok) LOGI("trace: f%u %s", s_frame, key);
        else LOGI("trace: f%u %s hr=%08X", s_frame, key, (unsigned)hr);
        // strip per-call detail that would flood the histogram
    } else {
        AddHist(key, sum);
    }
    if (!ok) LOGD("trace: FAILED %s hr=%08X", key, (unsigned)hr);
}

// ---------------------------------------------------------------------------------------------
// Thunk entry points
// ---------------------------------------------------------------------------------------------
static void __cdecl PreCall(VtRecord* rec, int idx, DWORD* stack) {
    if (t_internal || t_depth >= 95) return;
    Shadow& s = t_shadow[t_depth++];
    s.rec = rec;
    s.idx = idx;
    s.ret = (void*)(DWORD_PTR)stack[0];
    s.self = (void*)(DWORD_PTR)stack[1];
    memcpy(s.args, stack + 2, sizeof(s.args));
    s.fromGame = stack[0] >= s_exeLo && stack[0] < s_exeHi;
    s.detail[0] = 0;
    stack[0] = (DWORD)(DWORD_PTR)s_postThunk;
    if (s.fromGame) {
        std::lock_guard<std::recursive_mutex> lock(s_mutex);
        ++rec->gameCalls[idx];
        DecodePre(s);
    } else {
        ++rec->innerCalls[idx];
    }
}

static void* __cdecl PostCall(HRESULT hr) {
    Shadow& s = t_shadow[--t_depth];
    if (s.fromGame) {
        std::lock_guard<std::recursive_mutex> lock(s_mutex);
        DecodePost(s, hr);
    }
    return s.ret;
}

// ---------------------------------------------------------------------------------------------
// Public
// ---------------------------------------------------------------------------------------------
void HookDirectDraw(void* directDraw) {
    HMODULE exe = GetModuleHandleW(nullptr);
    auto* dos = (IMAGE_DOS_HEADER*)exe;
    auto* nt = (IMAGE_NT_HEADERS*)((BYTE*)exe + dos->e_lfanew);
    s_exeLo = (DWORD_PTR)exe;
    s_exeHi = s_exeLo + nt->OptionalHeader.SizeOfImage;
    s_verboseFrames = VerboseFramesSetting();
    HookObject(directDraw, FindIface("IDirectDraw"));
}

void WriteSummary() {
    std::lock_guard<std::recursive_mutex> lock(s_mutex);
    std::wstring path = g_rt.dir + L"hardwar-reset-trace.txt";
    FILE* f = _wfopen(path.c_str(), L"w");
    if (!f) return;
    fprintf(f, "Hardwar Reset call trace, %u frames presented\n\n== calls made by the game, per interface method ==\n", s_frame);
    for (auto& kv : s_records) {
        VtRecord* r = kv.second;
        bool any = false;
        for (int i = 0; i < r->info->count && i < kMaxMethods; ++i) any = any || r->gameCalls[i];
        if (!any) continue;
        fprintf(f, "%s\n", r->info->name);
        for (int i = 0; i < r->info->count && i < kMaxMethods; ++i)
            if (r->gameCalls[i]) fprintf(f, "    %-32s %llu\n", r->info->methods[i], r->gameCalls[i]);
    }
    fprintf(f, "\n== distinct calls (count, sum, first frame) ==\n");
    for (auto& kv : s_hist) fprintf(f, "%10llu %12llu  f%-6u %s\n", kv.second.calls, kv.second.sum, kv.second.firstFrame, kv.first.c_str());
    fclose(f);
}

}  // namespace hw::trace
