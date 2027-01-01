// The Direct3D 6 device and viewport.
//
// The game does its own transformation, lighting and clipping and hands over finished
// screen-space polygons, mostly one small triangle fan per call, together with render states and
// texture stage states. This turns them into triangle lists and a gfx::DrawState for the backend.
#include <intrin.h>

#include <algorithm>
#include <cstring>

#include "ddraw/dd.h"
#include "runtime.h"
#include "scene/scene.h"

namespace hw::dd {

namespace {

const int kStages = 8;
const int kStageStates = 33;

class Viewport final : public IDirect3DViewport3Stub {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (!out) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDirect3DViewport3 || riid == IID_IDirect3DViewport2 || riid == IID_IDirect3DViewport) {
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
    HRESULT STDMETHODCALLTYPE Initialize(LPDIRECT3D) override { return DDERR_ALREADYINITIALIZED; }
    HRESULT STDMETHODCALLTYPE GetViewport(LPD3DVIEWPORT v) override {
        if (!v) return DDERR_INVALIDPARAMS;
        DWORD size = v->dwSize;
        memset(v, 0, sizeof(*v));
        v->dwSize = size;
        v->dwX = vp_.dwX;
        v->dwY = vp_.dwY;
        v->dwWidth = vp_.dwWidth;
        v->dwHeight = vp_.dwHeight;
        v->dvScaleX = vp_.dwWidth / 2.0f;
        v->dvScaleY = vp_.dwHeight / 2.0f;
        v->dvMaxX = v->dvMaxY = 1.0f;
        v->dvMinZ = vp_.dvMinZ;
        v->dvMaxZ = vp_.dvMaxZ;
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE SetViewport(LPD3DVIEWPORT v) override {
        if (!v) return DDERR_INVALIDPARAMS;
        vp_.dwX = v->dwX;
        vp_.dwY = v->dwY;
        vp_.dwWidth = v->dwWidth;
        vp_.dwHeight = v->dwHeight;
        vp_.dvMinZ = v->dvMinZ;
        vp_.dvMaxZ = v->dvMaxZ;
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE SetBackground(D3DMATERIALHANDLE) override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE Clear(DWORD count, LPD3DRECT rects, DWORD flags) override { return Clear2(count, rects, flags, 0, 1.0f, 0); }
    HRESULT STDMETHODCALLTYPE AddLight(LPDIRECT3DLIGHT) override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE DeleteLight(LPDIRECT3DLIGHT) override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE GetViewport2(LPD3DVIEWPORT2 v) override {
        if (!v) return DDERR_INVALIDPARAMS;
        DWORD size = v->dwSize;
        *v = vp_;
        v->dwSize = size;
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE SetViewport2(LPD3DVIEWPORT2 v) override {
        if (!v) return DDERR_INVALIDPARAMS;
        vp_ = *v;
        LOGI("d3d: viewport (%lu,%lu) %lux%lu", v->dwX, v->dwY, v->dwWidth, v->dwHeight);
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE Clear2(DWORD count, LPD3DRECT rects, DWORD flags, D3DCOLOR color, D3DVALUE z, DWORD) override {
        gfx::Backend* be = g_display.backend;
        if (!be) return D3D_OK;
        bool target = (flags & D3DCLEAR_TARGET) != 0, depth = (flags & D3DCLEAR_ZBUFFER) != 0;
        if (!target && !depth) return D3D_OK;
        if (count == 0 || !rects) {
            be->Clear(nullptr, target, color, depth, z);
            return D3D_OK;
        }
        for (DWORD i = 0; i < count; ++i) {
            RECT r = {rects[i].x1, rects[i].y1, rects[i].x2, rects[i].y2};
            be->Clear(&r, target, color, depth, z);
        }
        return D3D_OK;
    }

private:
    LONG ref_ = 1;
    D3DVIEWPORT2 vp_ = {};
};

class Device final : public IDirect3DDevice3Stub {
public:
    Device(Surface* target, IDirect3D3* d3d) : target_(target), d3d_(d3d) {
        if (target_) target_->AddRef();
        memset(rs_, 0, sizeof(rs_));
        memset(tss_, 0, sizeof(tss_));
        memset(tex_, 0, sizeof(tex_));
        memset(ls_, 0, sizeof(ls_));
        // Direct3D 6 defaults
        rs_[D3DRENDERSTATE_ZENABLE] = TRUE;
        rs_[D3DRENDERSTATE_FILLMODE] = D3DFILL_SOLID;
        rs_[D3DRENDERSTATE_SHADEMODE] = D3DSHADE_GOURAUD;
        rs_[D3DRENDERSTATE_ZWRITEENABLE] = TRUE;
        rs_[D3DRENDERSTATE_SRCBLEND] = D3DBLEND_ONE;
        rs_[D3DRENDERSTATE_DESTBLEND] = D3DBLEND_ZERO;
        rs_[D3DRENDERSTATE_CULLMODE] = D3DCULL_CCW;
        rs_[D3DRENDERSTATE_ZFUNC] = D3DCMP_LESSEQUAL;
        rs_[D3DRENDERSTATE_ALPHAFUNC] = D3DCMP_ALWAYS;
        rs_[D3DRENDERSTATE_SPECULARENABLE] = TRUE;
        rs_[D3DRENDERSTATE_TEXTUREPERSPECTIVE] = TRUE;
        rs_[D3DRENDERSTATE_TEXTUREFACTOR] = 0xFFFFFFFF;
        rs_[D3DRENDERSTATE_LASTPIXEL] = TRUE;
        for (int s = 0; s < kStages; ++s) {
            tss_[s][D3DTSS_COLOROP] = s == 0 ? D3DTOP_MODULATE : D3DTOP_DISABLE;
            tss_[s][D3DTSS_COLORARG1] = D3DTA_TEXTURE;
            tss_[s][D3DTSS_COLORARG2] = D3DTA_CURRENT;
            tss_[s][D3DTSS_ALPHAOP] = s == 0 ? D3DTOP_SELECTARG1 : D3DTOP_DISABLE;
            tss_[s][D3DTSS_ALPHAARG1] = D3DTA_TEXTURE;
            tss_[s][D3DTSS_ALPHAARG2] = D3DTA_CURRENT;
            tss_[s][D3DTSS_TEXCOORDINDEX] = (DWORD)s;
            tss_[s][D3DTSS_ADDRESS] = tss_[s][D3DTSS_ADDRESSU] = tss_[s][D3DTSS_ADDRESSV] = D3DTADDRESS_WRAP;
            tss_[s][D3DTSS_MAGFILTER] = D3DTFG_POINT;
            tss_[s][D3DTSS_MINFILTER] = D3DTFN_POINT;
            tss_[s][D3DTSS_MIPFILTER] = D3DTFP_NONE;
            tss_[s][D3DTSS_MAXANISOTROPY] = 1;
        }
        scratch_.reserve(4096);
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (!out) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDirect3DDevice3) {
            *out = this;
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        LOGI("d3d: device asked for an interface that is not implemented (%08lX-%04X-%04X)", riid.Data1, riid.Data2, riid.Data3);
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)InterlockedIncrement(&ref_); }
    ULONG STDMETHODCALLTYPE Release() override {
        LONG n = InterlockedDecrement(&ref_);
        if (n == 0) delete this;
        return (ULONG)n;
    }

    HRESULT STDMETHODCALLTYPE GetCaps(LPD3DDEVICEDESC hw, LPD3DDEVICEDESC hel) override {
        FillDeviceDesc(true, true, hw);
        FillDeviceDesc(true, false, hel);
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE GetStats(LPD3DSTATS s) override {
        if (s) {
            DWORD size = s->dwSize;
            memset(s, 0, sizeof(*s));
            s->dwSize = size;
        }
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE AddViewport(LPDIRECT3DVIEWPORT3 v) override { return v ? D3D_OK : DDERR_INVALIDPARAMS; }
    HRESULT STDMETHODCALLTYPE DeleteViewport(LPDIRECT3DVIEWPORT3 v) override {
        if (v && v == viewport_) {
            viewport_->Release();
            viewport_ = nullptr;
        }
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE EnumTextureFormats(LPD3DENUMPIXELFORMATSCALLBACK cb, LPVOID ctx) override { return EnumHalTextureFormats(cb, ctx); }
    HRESULT STDMETHODCALLTYPE BeginScene() override {
        g_display.sceneThisFrame = true;
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE EndScene() override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE GetDirect3D(LPDIRECT3D3* out) override {
        if (!out) return DDERR_INVALIDPARAMS;
        *out = d3d_;
        if (d3d_) d3d_->AddRef();
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE SetCurrentViewport(LPDIRECT3DVIEWPORT3 v) override {
        if (v) v->AddRef();
        if (viewport_) viewport_->Release();
        viewport_ = v;
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE GetCurrentViewport(LPDIRECT3DVIEWPORT3* out) override {
        if (!out) return DDERR_INVALIDPARAMS;
        *out = viewport_;
        if (!viewport_) return D3DERR_NOCURRENTVIEWPORT;
        viewport_->AddRef();
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE SetRenderTarget(LPDIRECTDRAWSURFACE4 s, DWORD) override {
        Surface* t = static_cast<Surface*>(s);
        if (t) t->AddRef();
        if (target_) target_->Release();
        target_ = t;
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE GetRenderTarget(LPDIRECTDRAWSURFACE4* out) override {
        if (!out) return DDERR_INVALIDPARAMS;
        *out = target_;
        if (target_) target_->AddRef();
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE GetRenderState(D3DRENDERSTATETYPE type, LPDWORD out) override {
        if (!out || (unsigned)type >= 256) return DDERR_INVALIDPARAMS;
        *out = rs_[type];
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE SetRenderState(D3DRENDERSTATETYPE type, DWORD value) override;
    HRESULT STDMETHODCALLTYPE GetLightState(D3DLIGHTSTATETYPE type, LPDWORD out) override {
        if (!out || (unsigned)type >= 16) return DDERR_INVALIDPARAMS;
        *out = ls_[type];
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE SetLightState(D3DLIGHTSTATETYPE type, DWORD value) override {
        if ((unsigned)type < 16) ls_[type] = value;
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE SetTransform(D3DTRANSFORMSTATETYPE type, LPD3DMATRIX m) override {
        if (m && (unsigned)type < 4) xf_[type] = *m;
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE GetTransform(D3DTRANSFORMSTATETYPE type, LPD3DMATRIX m) override {
        if (!m || (unsigned)type >= 4) return DDERR_INVALIDPARAMS;
        *m = xf_[type];
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE DrawPrimitive(D3DPRIMITIVETYPE type, DWORD fvf, LPVOID verts, DWORD count, DWORD) override {
        if (LogLevelNow() >= LOG_TRACE) NoteCaller(_ReturnAddress(), verts);
        return Emit(type, fvf, verts, count, nullptr, 0);
    }
    HRESULT STDMETHODCALLTYPE DrawIndexedPrimitive(D3DPRIMITIVETYPE type, DWORD fvf, LPVOID verts, DWORD count, LPWORD indices, DWORD indexCount,
                                                   DWORD) override {
        if (!indices) return DDERR_INVALIDPARAMS;
        return Emit(type, fvf, verts, count, indices, indexCount);
    }
    HRESULT STDMETHODCALLTYPE SetClipStatus(LPD3DCLIPSTATUS) override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE GetClipStatus(LPD3DCLIPSTATUS s) override {
        if (s) memset(s, 0, sizeof(*s));
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE GetTexture(DWORD stage, LPDIRECT3DTEXTURE2* out) override {
        if (!out || stage >= kStages) return DDERR_INVALIDPARAMS;
        *out = tex_[stage] ? tex_[stage]->AsTexture() : nullptr;
        if (tex_[stage]) tex_[stage]->AddRef();
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE SetTexture(DWORD stage, LPDIRECT3DTEXTURE2 t) override {
        if (stage >= kStages) return DDERR_INVALIDPARAMS;
        Surface* s = Surface::FromTexture(t);
        if (s == tex_[stage]) return D3D_OK;
        if (s) s->AddRef();
        if (tex_[stage]) tex_[stage]->Release();
        tex_[stage] = s;
        if (stage == 0) dirty_ = true;
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE GetTextureStageState(DWORD stage, D3DTEXTURESTAGESTATETYPE type, LPDWORD out) override {
        if (!out || stage >= kStages || (unsigned)type >= kStageStates) return DDERR_INVALIDPARAMS;
        *out = tss_[stage][type];
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE SetTextureStageState(DWORD stage, D3DTEXTURESTAGESTATETYPE type, DWORD value) override {
        if (stage >= kStages || (unsigned)type >= kStageStates) return D3D_OK;
        if (tss_[stage][type] == value) return D3D_OK;
        tss_[stage][type] = value;
        if (type == D3DTSS_ADDRESS) tss_[stage][D3DTSS_ADDRESSU] = tss_[stage][D3DTSS_ADDRESSV] = value;
        if (stage == 0) dirty_ = true;
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE ValidateDevice(LPDWORD passes) override {
        if (passes) *passes = 1;
        return D3D_OK;
    }

    // Log level 4 only: which game routines draw, and from which vertex buffers (for reverse engineering).
    void NoteCaller(void* ret, const void* verts) {
        for (int i = 0; i < callerCount_; ++i)
            if (callers_[i] == ret && callerVerts_[i] == verts) return;
        if (callerCount_ >= 24) return;
        callers_[callerCount_] = ret;
        callerVerts_[callerCount_++] = verts;
        LOGT("d3d: DrawPrimitive called from %p with vertices at %p", ret, verts);
    }

private:
    ~Device() {
        for (Surface*& s : tex_)
            if (s) s->Release();
        if (viewport_) viewport_->Release();
        if (target_) target_->Release();
    }
    void BuildState();
    HRESULT Emit(D3DPRIMITIVETYPE type, DWORD fvf, const void* verts, DWORD count, const WORD* indices, DWORD indexCount);

    LONG ref_ = 1;
    Surface* target_;
    IDirect3D3* d3d_;
    LPDIRECT3DVIEWPORT3 viewport_ = nullptr;
    DWORD rs_[256];
    DWORD tss_[kStages][kStageStates];
    Surface* tex_[kStages];
    DWORD ls_[16];
    D3DMATRIX xf_[4] = {};
    gfx::DrawState state_;
    bool dirty_ = true;
    std::vector<gfx::Vertex> scratch_;
    unsigned unsupportedFvf_ = 0;
    void* callers_[24] = {};
    const void* callerVerts_[24] = {};
    int callerCount_ = 0;
};

HRESULT Device::SetRenderState(D3DRENDERSTATETYPE type, DWORD value) {
    if ((unsigned)type >= 256) return D3D_OK;
    switch (type) {
        case D3DRENDERSTATE_TEXTUREHANDLE: {   // pre-DirectX 6 way of selecting the texture
            Surface* s = (Surface*)(DWORD_PTR)value;
            return SetTexture(0, s ? s->AsTexture() : nullptr);
        }
        case D3DRENDERSTATE_TEXTUREADDRESS:
            SetTextureStageState(0, D3DTSS_ADDRESS, value);
            break;
        case D3DRENDERSTATE_TEXTUREADDRESSU:
            SetTextureStageState(0, D3DTSS_ADDRESSU, value);
            break;
        case D3DRENDERSTATE_TEXTUREADDRESSV:
            SetTextureStageState(0, D3DTSS_ADDRESSV, value);
            break;
        case D3DRENDERSTATE_TEXTUREMAG:
            SetTextureStageState(0, D3DTSS_MAGFILTER, value == D3DFILTER_NEAREST ? D3DTFG_POINT : D3DTFG_LINEAR);
            break;
        case D3DRENDERSTATE_TEXTUREMIN:
            SetTextureStageState(0, D3DTSS_MINFILTER, value == D3DFILTER_NEAREST || value == D3DFILTER_MIPNEAREST ? D3DTFN_POINT : D3DTFN_LINEAR);
            SetTextureStageState(0, D3DTSS_MIPFILTER,
                                 value <= D3DFILTER_LINEAR ? D3DTFP_NONE : (value == D3DFILTER_MIPNEAREST || value == D3DFILTER_LINEARMIPNEAREST) ? D3DTFP_POINT : D3DTFP_LINEAR);
            break;
        case D3DRENDERSTATE_TEXTUREMAPBLEND: {   // pre-DirectX 6 blend modes, expressed as stage 0 operations
            DWORD colorOp = D3DTOP_MODULATE, alphaOp = D3DTOP_SELECTARG1;
            if (value == D3DTBLEND_DECAL || value == D3DTBLEND_COPY) colorOp = D3DTOP_SELECTARG1;
            else if (value == D3DTBLEND_DECALALPHA) colorOp = D3DTOP_BLENDTEXTUREALPHA, alphaOp = D3DTOP_SELECTARG2;
            else if (value == D3DTBLEND_MODULATEALPHA) alphaOp = D3DTOP_MODULATE;
            else if (value == D3DTBLEND_ADD) colorOp = D3DTOP_ADD, alphaOp = D3DTOP_SELECTARG2;
            SetTextureStageState(0, D3DTSS_COLOROP, colorOp);
            SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
            SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
            SetTextureStageState(0, D3DTSS_ALPHAOP, alphaOp);
            SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
            SetTextureStageState(0, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);
            break;
        }
        default:
            break;
    }
    if (rs_[type] != value) {
        rs_[type] = value;
        dirty_ = true;
    }
    return D3D_OK;
}

void Device::BuildState() {
    gfx::DrawState& s = state_;
    s.texture = tex_[0] ? tex_[0]->GpuTexture() : 0;
    s.fogColor = rs_[D3DRENDERSTATE_FOGCOLOR];
    s.textureFactor = rs_[D3DRENDERSTATE_TEXTUREFACTOR];
    s.zBias = (int32_t)rs_[D3DRENDERSTATE_ZBIAS];
    s.zEnable = rs_[D3DRENDERSTATE_ZENABLE] ? 1 : 0;
    s.zWrite = rs_[D3DRENDERSTATE_ZWRITEENABLE] ? 1 : 0;
    s.zFunc = (uint8_t)rs_[D3DRENDERSTATE_ZFUNC];
    s.blendEnable = rs_[D3DRENDERSTATE_ALPHABLENDENABLE] ? 1 : 0;
    DWORD src = rs_[D3DRENDERSTATE_SRCBLEND], dst = rs_[D3DRENDERSTATE_DESTBLEND];
    if (src == D3DBLEND_BOTHSRCALPHA) src = D3DBLEND_SRCALPHA, dst = D3DBLEND_INVSRCALPHA;
    else if (src == D3DBLEND_BOTHINVSRCALPHA) src = D3DBLEND_INVSRCALPHA, dst = D3DBLEND_SRCALPHA;
    s.srcBlend = (uint8_t)src;
    s.dstBlend = (uint8_t)dst;
    s.cullMode = (uint8_t)rs_[D3DRENDERSTATE_CULLMODE];
    s.flatShade = rs_[D3DRENDERSTATE_SHADEMODE] == D3DSHADE_FLAT ? 1 : 0;
    s.fogEnable = rs_[D3DRENDERSTATE_FOGENABLE] ? 1 : 0;
    s.specularEnable = rs_[D3DRENDERSTATE_SPECULARENABLE] ? 1 : 0;
    s.colorOp = (uint8_t)tss_[0][D3DTSS_COLOROP];
    s.colorArg1 = (uint8_t)tss_[0][D3DTSS_COLORARG1];
    s.colorArg2 = (uint8_t)tss_[0][D3DTSS_COLORARG2];
    s.alphaOp = (uint8_t)tss_[0][D3DTSS_ALPHAOP];
    s.alphaArg1 = (uint8_t)tss_[0][D3DTSS_ALPHAARG1];
    s.alphaArg2 = (uint8_t)tss_[0][D3DTSS_ALPHAARG2];
    s.alphaTestEnable = rs_[D3DRENDERSTATE_ALPHATESTENABLE] ? 1 : 0;
    s.alphaFunc = (uint8_t)rs_[D3DRENDERSTATE_ALPHAFUNC];
    s.alphaRef = (uint8_t)rs_[D3DRENDERSTATE_ALPHAREF];
    s.colorKeyEnable = rs_[D3DRENDERSTATE_COLORKEYENABLE] ? 1 : 0;
    s.minFilter = (uint8_t)tss_[0][D3DTSS_MINFILTER];
    s.magFilter = (uint8_t)tss_[0][D3DTSS_MAGFILTER];
    s.mipFilter = (uint8_t)tss_[0][D3DTSS_MIPFILTER];
    s.addressU = (uint8_t)tss_[0][D3DTSS_ADDRESSU];
    s.addressV = (uint8_t)tss_[0][D3DTSS_ADDRESSV];
    dirty_ = false;
}

HRESULT Device::Emit(D3DPRIMITIVETYPE type, DWORD fvf, const void* verts, DWORD count, const WORD* indices, DWORD indexCount) {
    gfx::Backend* be = g_display.backend;
    if (!be || !verts) return D3D_OK;
    DWORD n = indices ? indexCount : count;
    if (n == 0) return D3D_OK;

    if ((fvf & D3DFVF_POSITION_MASK) != D3DFVF_XYZRHW) {
        if (unsupportedFvf_++ < 3) LOGI("d3d: vertices that still need transforming (format %lX) are not supported; primitive skipped", fvf);
        return D3D_OK;
    }
    bool hasDiffuse = (fvf & D3DFVF_DIFFUSE) != 0, hasSpecular = (fvf & D3DFVF_SPECULAR) != 0;
    int texCount = (int)((fvf & D3DFVF_TEXCOUNT_MASK) >> D3DFVF_TEXCOUNT_SHIFT);
    int stride = 16 + (hasDiffuse ? 4 : 0) + (hasSpecular ? 4 : 0) + texCount * 8;
    // Position, diffuse, specular and the first texture coordinate in a row: exactly gfx::Vertex.
    bool direct = hasDiffuse && hasSpecular && texCount >= 1;
    int coordIndex = (int)tss_[0][D3DTSS_TEXCOORDINDEX];
    if (coordIndex != 0) direct = false;
    const BYTE* base = (const BYTE*)verts;

    auto fetch = [&](DWORD i, gfx::Vertex& out) {
        DWORD idx = indices ? indices[i] : i;
        const BYTE* p = base + (size_t)idx * stride;
        if (direct) {
            memcpy(&out, p, sizeof(gfx::Vertex));
            return;
        }
        memcpy(&out, p, 16);
        p += 16;
        out.diffuse = 0xFFFFFFFF;
        out.specular = 0xFF000000;
        if (hasDiffuse) {
            memcpy(&out.diffuse, p, 4);
            p += 4;
        }
        if (hasSpecular) {
            memcpy(&out.specular, p, 4);
            p += 4;
        }
        out.u = out.v = 0.0f;
        if (coordIndex < texCount) memcpy(&out.u, p + coordIndex * 8, 8);
    };

    scratch_.clear();
    gfx::Topology topo = gfx::Topology::Triangles;
    gfx::Vertex a, b, c;
    switch (type) {
        case D3DPT_TRIANGLEFAN:
            if (n < 3) return D3D_OK;
            // Triangle i of a fan is (i+1, i+2, 0): its first vertex supplies the colour under flat shading.
            fetch(0, a);
            fetch(1, b);
            for (DWORD i = 2; i < n; ++i) {
                fetch(i, c);
                scratch_.push_back(b);
                scratch_.push_back(c);
                scratch_.push_back(a);
                b = c;
            }
            break;
        case D3DPT_TRIANGLELIST:
            n -= n % 3;
            scratch_.resize(n);
            for (DWORD i = 0; i < n; ++i) fetch(i, scratch_[i]);
            break;
        case D3DPT_TRIANGLESTRIP:
            if (n < 3) return D3D_OK;
            fetch(0, a);
            fetch(1, b);
            for (DWORD i = 2; i < n; ++i) {
                fetch(i, c);
                scratch_.push_back(a);
                if (i & 1) {   // every second triangle is wound the other way
                    scratch_.push_back(c);
                    scratch_.push_back(b);
                } else {
                    scratch_.push_back(b);
                    scratch_.push_back(c);
                }
                a = b;
                b = c;
            }
            break;
        case D3DPT_LINELIST:
            topo = gfx::Topology::Lines;
            n -= n % 2;
            scratch_.resize(n);
            for (DWORD i = 0; i < n; ++i) fetch(i, scratch_[i]);
            break;
        case D3DPT_LINESTRIP:
            topo = gfx::Topology::Lines;
            if (n < 2) return D3D_OK;
            fetch(0, a);
            for (DWORD i = 1; i < n; ++i) {
                fetch(i, b);
                scratch_.push_back(a);
                scratch_.push_back(b);
                a = b;
            }
            break;
        case D3DPT_POINTLIST:
            topo = gfx::Topology::Points;
            scratch_.resize(n);
            for (DWORD i = 0; i < n; ++i) fetch(i, scratch_[i]);
            break;
        default:
            return DDERR_INVALIDPARAMS;
    }
    if (scratch_.empty()) return D3D_OK;

    if (dirty_ || (tex_[0] && tex_[0]->Dirty())) BuildState();
    state_.topology = (uint8_t)topo;
    scene::CaptureBeforeDraw();
    be->Draw(state_, scratch_.data(), (int)scratch_.size());
    return D3D_OK;
}

}  // namespace

HRESULT CreateDevice(Surface* target, IDirect3D3* d3d, LPDIRECT3DDEVICE3* out) {
    if (!out) return DDERR_INVALIDPARAMS;
    *out = nullptr;
    if (!target) return DDERR_INVALIDPARAMS;
    if (target->Kind() != SurfKind::Frame) {
        LOGE("d3d: the game asked for a device on a surface that is not its frame");
        return DDERR_INVALIDPARAMS;
    }
    if (!g_display.backend && !StartBackend(target->Width(), target->Height())) return DDERR_GENERIC;
    *out = new Device(target, d3d);
    LOGI("d3d: device created on the %dx%d frame", target->Width(), target->Height());
    return D3D_OK;
}

HRESULT CreateViewport(LPDIRECT3DVIEWPORT3* out) {
    if (!out) return DDERR_INVALIDPARAMS;
    *out = new Viewport();
    return D3D_OK;
}

}  // namespace hw::dd
