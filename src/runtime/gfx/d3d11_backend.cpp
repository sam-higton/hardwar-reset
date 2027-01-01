// Direct3D 11 implementation of the rendering backend (see backend.h).
#include "gfx/backend.h"

#include <d3d11_1.h>
#include <dxgi1_5.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_map>

#include "common/log.h"

#include "shaders/ao_blur_ps.h"
#include "shaders/ao_ps.h"
#include "shaders/bloom_ps.h"
#include "shaders/final_ps.h"
#include "shaders/lin_ms_ps.h"
#include "shaders/lin_ps.h"
#include "shaders/overlay_ps.h"
#include "shaders/overlay_scaled_ps.h"
#include "shaders/prep_ps.h"
#include "shaders/present_ps.h"
#include "shaders/quad_vs.h"
#include "shaders/scene_ps.h"
#include "shaders/scene_vs.h"

using Microsoft::WRL::ComPtr;

namespace hw::gfx {

namespace {

// Matches cbuffer DrawCB in shaders/scene.hlsli.
struct DrawCB {
    float fogColor[4];
    float texFactor[4];
    float invFrameSize[2];
    float zOffset;
    float alphaRef;
    int32_t colorOp, colorArg1, colorArg2, alphaOp;
    int32_t alphaArg1, alphaArg2, alphaFunc, flags;
    float texSize[4];
};
static_assert(sizeof(DrawCB) == 96, "DrawCB layout");

// Matches cbuffer QuadCB in shaders/quad_vs.hlsl.
struct QuadCB {
    float dstRect[4];
    float srcRect[4];
};

// Matches cbuffer OverlayCB in shaders/overlay_scaled_ps.hlsl.
struct OverlayCB {
    float dstRect[4];
    float texSize[2];
    float sharpness;
    float pad0;
};

// Matches cbuffer PostCB in shaders/post.hlsli.
struct PostCB {
    float sceneSize[4], outSize[4], srcSize[4], viewRect[4], depthFit[4], aoParams[4], bloomParams[4], colorParams[4], misc[4], blurDir[4];
};
static_assert(sizeof(PostCB) == 160, "PostCB layout");

enum : int32_t { FLAG_TEXTURE = 1, FLAG_FOG = 2, FLAG_SPECULAR = 4, FLAG_FLAT = 8, FLAG_ALPHATEST = 16, FLAG_COLORKEY = 32, FLAG_SMOOTHMAG = 64 };

// How the optional picture passes are set (see FinishScene); the launcher's sliders scale these.
const float kDebandThreshold = 0.006f;   // colour steps up to this size (white = 1) count as banding and are smoothed
// The glow. Its levels (tight to wide blurs of the bright parts) are weighted to add up to kBloomGain
// at full strength, so a large bright area gets at most that much of its own brightness laid over
// it and its surroundings, however many levels the frame's size gives. (Summed unweighted, a big
// light in the dark came out several times brighter than white, as a solid blob.)
const float kBloomGain = 1.2f;
const float kBloomSpread = 1.0f;         // each smaller (wider) level counts this much more than the one before
const float kBloomFloor = 0.6f;          // nothing darker than this glows, even where there is no haze (night, indoors)
const float kBloomKnee = 0.3f;           // from where the glow starts to where a pixel glows in full
const float kAoRadius = 0.3f;            // in the game's distance units; one is roughly 25 metres, going by the size of a moth

void SizeOf(float out[4], int w, int h) {
    out[0] = (float)w;
    out[1] = (float)h;
    out[2] = 1.0f / (float)w;
    out[3] = 1.0f / (float)h;
}

const int kVertexBufferVertices = 1 << 17;   // 4 MB of 32-byte vertices
const int kMaxBatchVertices = 1 << 15;

void ColorToFloat(uint32_t argb, float out[4]) {
    out[0] = ((argb >> 16) & 0xFF) / 255.0f;
    out[1] = ((argb >> 8) & 0xFF) / 255.0f;
    out[2] = (argb & 0xFF) / 255.0f;
    out[3] = ((argb >> 24) & 0xFF) / 255.0f;
}

D3D11_BLEND MapBlend(uint8_t b, bool alphaChannel) {
    switch (b) {
        case 1: return D3D11_BLEND_ZERO;
        case 2: return D3D11_BLEND_ONE;
        case 3: return alphaChannel ? D3D11_BLEND_SRC_ALPHA : D3D11_BLEND_SRC_COLOR;
        case 4: return alphaChannel ? D3D11_BLEND_INV_SRC_ALPHA : D3D11_BLEND_INV_SRC_COLOR;
        case 5: return D3D11_BLEND_SRC_ALPHA;
        case 6: return D3D11_BLEND_INV_SRC_ALPHA;
        case 7: return D3D11_BLEND_DEST_ALPHA;
        case 8: return D3D11_BLEND_INV_DEST_ALPHA;
        case 9: return alphaChannel ? D3D11_BLEND_DEST_ALPHA : D3D11_BLEND_DEST_COLOR;
        case 10: return alphaChannel ? D3D11_BLEND_INV_DEST_ALPHA : D3D11_BLEND_INV_DEST_COLOR;
        case 11: return alphaChannel ? D3D11_BLEND_ONE : D3D11_BLEND_SRC_ALPHA_SAT;
        default: return D3D11_BLEND_ONE;
    }
}

D3D11_TEXTURE_ADDRESS_MODE MapAddress(uint8_t a) {
    switch (a) {
        case 2: return D3D11_TEXTURE_ADDRESS_MIRROR;
        case 3: return D3D11_TEXTURE_ADDRESS_CLAMP;
        case 4: return D3D11_TEXTURE_ADDRESS_BORDER;
        default: return D3D11_TEXTURE_ADDRESS_WRAP;
    }
}

class D3D11Backend final : public Backend {
public:
    bool Init(HWND window, const Settings& settings) override;
    bool SetFrameSize(int width, int height) override;
    int FrameWidth() const override { return fw_; }
    int FrameHeight() const override { return fh_; }
    int RenderWidth() const override { return rw_; }
    int RenderHeight() const override { return rh_; }
    TextureId CreateTexture(int width, int height) override;
    void UpdateTexture(TextureId id, const uint32_t* bgra, int pitchBytes) override;
    void DestroyTexture(TextureId id) override;
    void Clear(const RECT* rect, bool color, uint32_t argb, bool depth, float z) override;
    void SetSceneBox(const FrameRectF* box) override;
    void Draw(const DrawState& state, const Vertex* vertices, int count) override;
    void Overlay(const uint32_t* pixels, int pitchBytes, const RECT* rects, int count, const FrameRectF* place) override;
    PresentRect Present() override;
    bool ReadFrame(std::vector<uint32_t>& bgra, int& width, int& height) override;
    const char* Name() const override { return "Direct3D 11"; }

private:
    struct Tex {
        ComPtr<ID3D11Texture2D> tex;
        ComPtr<ID3D11ShaderResourceView> srv;
        int w = 0, h = 0;
        bool mips = false;
        bool used = false;
    };
    struct Target {   // a picture that can be drawn into and then read as a texture
        ComPtr<ID3D11Texture2D> tex;
        ComPtr<ID3D11RenderTargetView> rtv;
        ComPtr<ID3D11ShaderResourceView> srv;
        int w = 0, h = 0;
    };
    enum class Pipe { None, Scene, Overlay, Present };

    bool CreateSwapChain();
    bool EnsureBackBuffer();
    void WantedRenderSize(int& w, int& h) const;
    bool CreateTargets(int width, int height);
    void Flush();
    void UseScenePipeline();
    D3D11_VIEWPORT SceneViewport() const;
    void ApplyState(const DrawState& s);
    void ResolveFrame();
    bool WantsPost() const;
    bool MakeTarget(Target& t, int w, int h, DXGI_FORMAT format);
    D3D11_RECT GameRectIn(const RECT& r, int tw, int th) const;
    void FinishScene();
    void RunPass(const Target& to, ID3D11PixelShader* ps, PostCB& cb, int srcW, int srcH, ID3D11ShaderResourceView* s0, ID3D11ShaderResourceView* s1 = nullptr,
                 ID3D11ShaderResourceView* s2 = nullptr, const D3D11_RECT* scissor = nullptr);
    ID3D11BlendState* BlendFor(const DrawState& s);
    ID3D11DepthStencilState* DepthFor(const DrawState& s);
    ID3D11RasterizerState* RasterFor(const DrawState& s);
    ID3D11SamplerState* SamplerFor(const DrawState& s, bool hasMips);

    HWND hwnd_ = nullptr;
    Settings set_;
    ComPtr<ID3D11Device> dev_;
    ComPtr<ID3D11DeviceContext> ctx_;
    ComPtr<ID3D11DeviceContext1> ctx1_;
    ComPtr<IDXGIFactory2> factory_;
    ComPtr<IDXGISwapChain1> swap_;
    ComPtr<ID3D11RenderTargetView> backRtv_;
    bool tearing_ = false;
    int swapW_ = 0, swapH_ = 0;
    UINT swapFlags_ = 0;

    int fw_ = 0, fh_ = 0;   // the game's resolution: vertex positions, clear rectangles, the overlay
    int rw_ = 0, rh_ = 0;   // the frame's resolution: what is shown
    int sw_ = 0, sh_ = 0;   // the 3D view's resolution: the frame's, or larger when supersampling
    int samples_ = 1;
    ComPtr<ID3D11Texture2D> color_, depth_, resolved_, staging_, overlayTex_;
    ComPtr<ID3D11RenderTargetView> rtv_, overlayRtv_;
    std::vector<uint32_t> keyFill_;
    ComPtr<ID3D11DepthStencilView> dsv_;
    ComPtr<ID3D11ShaderResourceView> frameSrv_, overlaySrv_;
    bool frameResolved_ = false;

    ComPtr<ID3D11VertexShader> sceneVs_, quadVs_;
    ComPtr<ID3D11PixelShader> scenePs_, overlayPs_, overlayScaledPs_, presentPs_;
    ComPtr<ID3D11InputLayout> layout_;
    ComPtr<ID3D11Buffer> vb_, drawCb_, quadCb_, overlayCb_;
    int vbPos_ = 0;
    ComPtr<ID3D11SamplerState> pointSampler_, linearSampler_;
    ComPtr<ID3D11BlendState> opaqueBlend_, premultBlend_;
    ComPtr<ID3D11DepthStencilState> noDepth_;
    ComPtr<ID3D11RasterizerState> scissorRaster_, plainRaster_;

    std::unordered_map<uint32_t, ComPtr<ID3D11BlendState>> blends_;
    std::unordered_map<uint32_t, ComPtr<ID3D11DepthStencilState>> depths_;
    std::unordered_map<uint32_t, ComPtr<ID3D11RasterizerState>> rasters_;
    std::unordered_map<uint32_t, ComPtr<ID3D11SamplerState>> samplers_;

    std::vector<Tex> textures_;
    std::vector<Vertex> batch_;
    DrawState batchState_;
    Pipe pipe_ = Pipe::None;
    bool boxed_ = false;      // see SetSceneBox
    FrameRectF box_ = {};
    bool haveApplied_ = false;
    DrawState applied_;
    DrawCB cbShadow_ = {};
    bool cbValid_ = false;
    unsigned unknownTextureWarnings_ = 0;

    // The optional picture passes (FinishScene). With post_ off none of this exists and the
    // frame is drawn as it always was: 3D and 2D into the one picture, which is then shown.
    bool post_ = false;
    bool aoOn_ = false, bloomOn_ = false;
    DXGI_FORMAT sceneFormat_ = DXGI_FORMAT_B8G8R8A8_UNORM;
    bool sceneDirty_ = false;     // 3D was drawn since the view was last finished
    bool hudThisFrame_ = false;   // 2D was laid over the frame since the last present
    bool warnedLate3d_ = false;
    bool late_ = false;           // 3D was drawn after this frame's 2D: see FinishScene
    float lateX0_ = 0, lateY0_ = 0, lateX1_ = 0, lateY1_ = 0;   // what that 3D covers, in the game's pixels
    Target out_;                  // the frame as shown: the finished 3D view with the 2D over it
    Target prep_;                 // the view at the frame's size, debanded
    Target dist_, aoA_, aoB_;     // distance from the viewer; occlusion, and its blur's other half
    std::vector<Target> bloom_;   // the glow's chain of ever smaller pictures
    ComPtr<ID3D11ShaderResourceView> depthSrv_;
    ComPtr<ID3D11PixelShader> prepPs_, linPs_, linMsPs_, aoPs_, aoBlurPs_, bloomPs_, finalPs_;
    ComPtr<ID3D11Buffer> postCb_;
    ComPtr<ID3D11BlendState> addBlend_;
    // this frame's depth-writing vertices: sums for the line through (distance, depth squared)
    double fitN_ = 0, fitW_ = 0, fitY_ = 0, fitWW_ = 0, fitWY_ = 0;
    float fitNear_ = 0.0f, fitScale_ = 0.0f;   // distance = near + depth * depth * scale; scale 0 = not known yet
    uint32_t hazeColor_ = 0;                   // the fog colour of this frame's 3D: the colour of the sky
};

bool D3D11Backend::Init(HWND window, const Settings& settings) {
    hwnd_ = window;
    set_ = settings;

    // Use the graphics adapter that drives the monitor the game window is on.
    ComPtr<IDXGIFactory1> factory1;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory1)))) {
        LOGE("d3d11: CreateDXGIFactory1 failed");
        return false;
    }
    HMONITOR monitor = MonitorFromWindow(window, MONITOR_DEFAULTTOPRIMARY);
    ComPtr<IDXGIAdapter1> chosen;
    for (UINT a = 0;; ++a) {
        ComPtr<IDXGIAdapter1> adapter;
        if (factory1->EnumAdapters1(a, &adapter) == DXGI_ERROR_NOT_FOUND) break;
        for (UINT o = 0; !chosen; ++o) {
            ComPtr<IDXGIOutput> output;
            if (adapter->EnumOutputs(o, &output) == DXGI_ERROR_NOT_FOUND) break;
            DXGI_OUTPUT_DESC od;
            if (SUCCEEDED(output->GetDesc(&od)) && od.Monitor == monitor) chosen = adapter;
        }
        if (chosen) break;
    }

    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
    D3D_FEATURE_LEVEL got = D3D_FEATURE_LEVEL_10_0;
    HRESULT hr = D3D11CreateDevice(chosen.Get(), chosen ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                   D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, (UINT)std::size(levels), D3D11_SDK_VERSION, &dev_, &got, &ctx_);
    if (FAILED(hr)) {
        LOGE("d3d11: D3D11CreateDevice failed (%08X)", (unsigned)hr);
        return false;
    }
    ctx_.As(&ctx1_);

    ComPtr<IDXGIDevice> dxgiDevice;
    ComPtr<IDXGIAdapter> adapter;
    dev_.As(&dxgiDevice);
    dxgiDevice->GetAdapter(&adapter);
    DXGI_ADAPTER_DESC ad = {};
    adapter->GetDesc(&ad);
    adapter->GetParent(IID_PPV_ARGS(&factory_));
    char name[160];
    WideCharToMultiByte(CP_UTF8, 0, ad.Description, -1, name, sizeof(name), nullptr, nullptr);
    LOGI("d3d11: device on '%s', feature level %X", name, (unsigned)got);
    if (!factory_) {
        LOGE("d3d11: DXGI 1.2 is not available");
        return false;
    }

    ComPtr<IDXGIFactory5> factory5;
    if (SUCCEEDED(factory_.As(&factory5))) {
        BOOL allow = FALSE;
        if (SUCCEEDED(factory5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &allow, sizeof(allow)))) tearing_ = allow != FALSE;
    }

    if (!CreateSwapChain()) return false;

    // shaders and fixed objects
    if (FAILED(dev_->CreateVertexShader(g_scene_vs, sizeof(g_scene_vs), nullptr, &sceneVs_)) ||
        FAILED(dev_->CreatePixelShader(g_scene_ps, sizeof(g_scene_ps), nullptr, &scenePs_)) ||
        FAILED(dev_->CreateVertexShader(g_quad_vs, sizeof(g_quad_vs), nullptr, &quadVs_)) ||
        FAILED(dev_->CreatePixelShader(g_overlay_ps, sizeof(g_overlay_ps), nullptr, &overlayPs_)) ||
        FAILED(dev_->CreatePixelShader(g_overlay_scaled_ps, sizeof(g_overlay_scaled_ps), nullptr, &overlayScaledPs_)) ||
        FAILED(dev_->CreatePixelShader(g_present_ps, sizeof(g_present_ps), nullptr, &presentPs_))) {
        LOGE("d3d11: shader creation failed");
        return false;
    }
    const D3D11_INPUT_ELEMENT_DESC il[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"COLOR", 0, DXGI_FORMAT_B8G8R8A8_UNORM, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"COLOR", 1, DXGI_FORMAT_B8G8R8A8_UNORM, 0, 20, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    if (FAILED(dev_->CreateInputLayout(il, (UINT)std::size(il), g_scene_vs, sizeof(g_scene_vs), &layout_))) {
        LOGE("d3d11: input layout creation failed");
        return false;
    }

    D3D11_BUFFER_DESC bd = {};
    bd.ByteWidth = kVertexBufferVertices * sizeof(Vertex);
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(dev_->CreateBuffer(&bd, nullptr, &vb_))) return false;
    bd.ByteWidth = sizeof(DrawCB);
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    if (FAILED(dev_->CreateBuffer(&bd, nullptr, &drawCb_))) return false;
    bd.ByteWidth = sizeof(QuadCB);
    if (FAILED(dev_->CreateBuffer(&bd, nullptr, &quadCb_))) return false;
    bd.ByteWidth = sizeof(OverlayCB);
    if (FAILED(dev_->CreateBuffer(&bd, nullptr, &overlayCb_))) return false;

    D3D11_SAMPLER_DESC sd = {};
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    dev_->CreateSamplerState(&sd, &pointSampler_);
    sd.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
    dev_->CreateSamplerState(&sd, &linearSampler_);

    D3D11_BLEND_DESC bl = {};
    bl.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    dev_->CreateBlendState(&bl, &opaqueBlend_);
    bl.RenderTarget[0].BlendEnable = TRUE;
    bl.RenderTarget[0].SrcBlend = bl.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    bl.RenderTarget[0].DestBlend = bl.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    bl.RenderTarget[0].BlendOp = bl.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    dev_->CreateBlendState(&bl, &premultBlend_);

    D3D11_DEPTH_STENCIL_DESC dd = {};
    dd.DepthEnable = FALSE;
    dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    dd.DepthFunc = D3D11_COMPARISON_ALWAYS;
    dev_->CreateDepthStencilState(&dd, &noDepth_);

    D3D11_RASTERIZER_DESC rd = {};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.DepthClipEnable = FALSE;
    dev_->CreateRasterizerState(&rd, &plainRaster_);
    rd.ScissorEnable = TRUE;
    dev_->CreateRasterizerState(&rd, &scissorRaster_);

    batch_.reserve(kMaxBatchVertices + 64);

    // The optional picture passes. If anything for them cannot be made, the frame is drawn the plain way.
    post_ = WantsPost();
    if (post_) {
        bd.ByteWidth = sizeof(PostCB);   // bd still describes a constant buffer
        D3D11_BLEND_DESC add = {};
        add.RenderTarget[0].BlendEnable = TRUE;
        add.RenderTarget[0].SrcBlend = add.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
        add.RenderTarget[0].DestBlend = add.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE;
        add.RenderTarget[0].BlendOp = add.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
        add.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        if (FAILED(dev_->CreateBuffer(&bd, nullptr, &postCb_)) || FAILED(dev_->CreateBlendState(&add, &addBlend_)) ||
            FAILED(dev_->CreatePixelShader(g_prep_ps, sizeof(g_prep_ps), nullptr, &prepPs_)) ||
            FAILED(dev_->CreatePixelShader(g_lin_ps, sizeof(g_lin_ps), nullptr, &linPs_)) ||
            FAILED(dev_->CreatePixelShader(g_ao_ps, sizeof(g_ao_ps), nullptr, &aoPs_)) ||
            FAILED(dev_->CreatePixelShader(g_ao_blur_ps, sizeof(g_ao_blur_ps), nullptr, &aoBlurPs_)) ||
            FAILED(dev_->CreatePixelShader(g_bloom_ps, sizeof(g_bloom_ps), nullptr, &bloomPs_)) ||
            FAILED(dev_->CreatePixelShader(g_final_ps, sizeof(g_final_ps), nullptr, &finalPs_))) {
            LOGE("d3d11: the picture options cannot be set up on this machine; they are off");
            post_ = false;
        }
        // only graphics hardware from Direct3D 10.1 on takes this one; without it, occlusion works with anti-aliasing off
        if (post_ && FAILED(dev_->CreatePixelShader(g_lin_ms_ps, sizeof(g_lin_ms_ps), nullptr, &linMsPs_))) linMsPs_.Reset();
    }
    return true;
}

bool D3D11Backend::CreateSwapChain() {
    DXGI_SWAP_CHAIN_DESC1 sc = {};
    sc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    sc.SampleDesc.Count = 1;
    sc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sc.BufferCount = 2;
    sc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    sc.Scaling = DXGI_SCALING_STRETCH;
    sc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    swapFlags_ = tearing_ ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;
    sc.Flags = swapFlags_;
    HRESULT hr = factory_->CreateSwapChainForHwnd(dev_.Get(), hwnd_, &sc, nullptr, nullptr, &swap_);
    if (FAILED(hr)) {
        // older systems: blt model
        sc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
        sc.BufferCount = 1;
        sc.Flags = swapFlags_ = 0;
        tearing_ = false;
        hr = factory_->CreateSwapChainForHwnd(dev_.Get(), hwnd_, &sc, nullptr, nullptr, &swap_);
    }
    if (FAILED(hr)) {
        LOGE("d3d11: swap chain creation failed (%08X)", (unsigned)hr);
        return false;
    }
    factory_->MakeWindowAssociation(hwnd_, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES);
    swapW_ = swapH_ = 0;
    return EnsureBackBuffer();
}

// Keeps the swap chain the size of the window's client area. Returns false while the window has no area.
bool D3D11Backend::EnsureBackBuffer() {
    RECT rc;
    if (!GetClientRect(hwnd_, &rc)) return false;
    int w = rc.right - rc.left, h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) return false;
    if (backRtv_ && w == swapW_ && h == swapH_) return true;
    ctx_->OMSetRenderTargets(0, nullptr, nullptr);
    pipe_ = Pipe::None;
    backRtv_.Reset();
    if (swapW_ != 0 || swapH_ != 0) {
        HRESULT hr = swap_->ResizeBuffers(0, (UINT)w, (UINT)h, DXGI_FORMAT_UNKNOWN, swapFlags_);
        if (FAILED(hr)) {
            LOGE("d3d11: ResizeBuffers(%d,%d) failed (%08X)", w, h, (unsigned)hr);
            return false;
        }
    } else {
        DXGI_SWAP_CHAIN_DESC1 d = {};
        swap_->GetDesc1(&d);
        if ((int)d.Width != w || (int)d.Height != h) swap_->ResizeBuffers(0, (UINT)w, (UINT)h, DXGI_FORMAT_UNKNOWN, swapFlags_);
    }
    ComPtr<ID3D11Texture2D> back;
    if (FAILED(swap_->GetBuffer(0, IID_PPV_ARGS(&back))) || FAILED(dev_->CreateRenderTargetView(back.Get(), nullptr, &backRtv_))) {
        LOGE("d3d11: cannot get the swap chain back buffer");
        return false;
    }
    swapW_ = w;
    swapH_ = h;
    LOGI("d3d11: presenting into a %dx%d window", w, h);
    return true;
}

bool D3D11Backend::SetFrameSize(int width, int height) {
    if (width <= 0 || height <= 0) return false;
    if (width == fw_ && height == fh_ && color_) return true;
    Flush();
    ctx_->OMSetRenderTargets(0, nullptr, nullptr);
    pipe_ = Pipe::None;

    // the overlay keeps the game's resolution
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = (UINT)width;
    td.Height = (UINT)height;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    overlayTex_.Reset(); overlaySrv_.Reset(); overlayRtv_.Reset();
    keyFill_.clear();
    if (FAILED(dev_->CreateTexture2D(&td, nullptr, &overlayTex_)) || FAILED(dev_->CreateShaderResourceView(overlayTex_.Get(), nullptr, &overlaySrv_)) ||
        FAILED(dev_->CreateRenderTargetView(overlayTex_.Get(), nullptr, &overlayRtv_))) {
        LOGE("d3d11: cannot create the %dx%d overlay", width, height);
        return false;
    }
    const float untouched[4] = {0, 0, 0, 1};   // kOverlayUntouched
    ctx_->ClearRenderTargetView(overlayRtv_.Get(), untouched);

    fw_ = width;
    fh_ = height;
    int w, h;
    WantedRenderSize(w, h);
    return CreateTargets(w, h);
}

// The size the frame should be kept at: the size it is shown at when that is larger than the
// game's resolution (so 3D is drawn with every pixel the window has), else the game's.
void D3D11Backend::WantedRenderSize(int& w, int& h) const {
    w = fw_;
    h = fh_;
    if (!set_.nativeScale || swapW_ <= 0 || swapH_ <= 0) return;
    double scale = std::min((double)swapW_ / fw_, (double)swapH_ / fh_);
    if (scale <= 1.0) return;
    w = std::clamp((int)std::lround(fw_ * scale), fw_, std::min(swapW_, 16384));
    h = std::clamp((int)std::lround(fh_ * scale), fh_, std::min(swapH_, 16384));
}

bool D3D11Backend::WantsPost() const {
    return set_.supersample > 1.01f || set_.deband || set_.sharpen > 0.0f || set_.bloom > 0.0f || set_.ambientOcclusion > 0.0f ||
           std::fabs(set_.brightness - 1.0f) > 0.001f || std::fabs(set_.contrast - 1.0f) > 0.001f || std::fabs(set_.saturation - 1.0f) > 0.001f;
}

bool D3D11Backend::MakeTarget(Target& t, int w, int h, DXGI_FORMAT format) {
    t = Target();
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = (UINT)w;
    td.Height = (UINT)h;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = format;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(dev_->CreateTexture2D(&td, nullptr, &t.tex)) || FAILED(dev_->CreateRenderTargetView(t.tex.Get(), nullptr, &t.rtv)) ||
        FAILED(dev_->CreateShaderResourceView(t.tex.Get(), nullptr, &t.srv))) {
        LOGE("d3d11: cannot create a %dx%d picture (format %d) for the picture options", w, h, (int)format);
        t = Target();
        return false;
    }
    t.w = w;
    t.h = h;
    return true;
}

// Creates what a frame of width x height is drawn with. Without the picture options that is one
// picture for 3D and 2D alike. With them, the 3D view has its own: larger than the frame when
// supersampling, and in finer colour steps when debanding (what is drawn then keeps the gradual
// changes that 8 bits a channel would round into bands); the frame itself is out_.
bool D3D11Backend::CreateTargets(int width, int height) {
    Flush();
    ctx_->OMSetRenderTargets(0, nullptr, nullptr);
    pipe_ = Pipe::None;

    double ss = post_ ? std::clamp((double)set_.supersample, 1.0, 2.0) : 1.0;
    int sw = std::max(width, std::min(16384, (int)std::lround(width * ss))), sh = std::max(height, std::min(16384, (int)std::lround(height * ss)));
    sceneFormat_ = post_ && set_.deband ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_B8G8R8A8_UNORM;
    bool wantAo = post_ && set_.ambientOcclusion > 0.0f;

    samples_ = 1;
    for (int s = std::clamp(set_.msaa, 1, 8); s > 1; s >>= 1) {
        UINT q = 0, qd = 0;
        if (SUCCEEDED(dev_->CheckMultisampleQualityLevels(sceneFormat_, (UINT)s, &q)) && q > 0 &&
            SUCCEEDED(dev_->CheckMultisampleQualityLevels(DXGI_FORMAT_D32_FLOAT, (UINT)s, &qd)) && qd > 0) {
            samples_ = s;
            break;
        }
    }

    if (wantAo && samples_ > 1 && !linMsPs_) {
        LOGI("d3d11: this graphics hardware cannot read an anti-aliased depth buffer; ambient occlusion is off while anti-aliasing is on");
        wantAo = false;
    }

    D3D11_TEXTURE2D_DESC td = {};
    td.Width = (UINT)sw;
    td.Height = (UINT)sh;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = sceneFormat_;
    td.SampleDesc.Count = (UINT)samples_;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | (samples_ == 1 ? D3D11_BIND_SHADER_RESOURCE : 0);
    color_.Reset(); depth_.Reset(); resolved_.Reset(); staging_.Reset();
    rtv_.Reset(); dsv_.Reset(); frameSrv_.Reset(); depthSrv_.Reset();
    out_ = Target(); prep_ = Target(); dist_ = Target(); aoA_ = Target(); aoB_ = Target();
    bloom_.clear();
    aoOn_ = bloomOn_ = false;
    // A view too large for the graphics memory: without supersampling it may still fit.
    auto failed = [&](const char* what) {
        LOGE("d3d11: cannot create the %s for a %dx%d view (x%d)", what, sw, sh, samples_);
        if (sw == width && sh == height) return false;
        LOGI("d3d11: supersampling is off for this run");
        set_.supersample = 1.0f;
        post_ = WantsPost();
        return CreateTargets(width, height);
    };
    if (FAILED(dev_->CreateTexture2D(&td, nullptr, &color_)) || FAILED(dev_->CreateRenderTargetView(color_.Get(), nullptr, &rtv_))) return failed("frame");

    // The depth buffer; readable as a texture when the occlusion pass wants it.
    D3D11_DEPTH_STENCIL_VIEW_DESC dvd = {};
    dvd.Format = DXGI_FORMAT_D32_FLOAT;
    dvd.ViewDimension = samples_ > 1 ? D3D11_DSV_DIMENSION_TEXTURE2DMS : D3D11_DSV_DIMENSION_TEXTURE2D;
    td.Format = wantAo ? DXGI_FORMAT_R32_TYPELESS : DXGI_FORMAT_D32_FLOAT;
    td.BindFlags = D3D11_BIND_DEPTH_STENCIL | (wantAo ? D3D11_BIND_SHADER_RESOURCE : 0);
    HRESULT hr = dev_->CreateTexture2D(&td, nullptr, &depth_);
    if (SUCCEEDED(hr) && wantAo) {
        D3D11_SHADER_RESOURCE_VIEW_DESC svd = {};
        svd.Format = DXGI_FORMAT_R32_FLOAT;
        svd.ViewDimension = samples_ > 1 ? D3D11_SRV_DIMENSION_TEXTURE2DMS : D3D11_SRV_DIMENSION_TEXTURE2D;
        if (samples_ == 1) svd.Texture2D.MipLevels = 1;
        hr = dev_->CreateShaderResourceView(depth_.Get(), &svd, &depthSrv_);
    }
    if (FAILED(hr) && wantAo) {
        LOGI("d3d11: this graphics hardware cannot read the depth buffer as a texture; ambient occlusion is off");
        wantAo = false;
        depth_.Reset();
        depthSrv_.Reset();
        td.Format = DXGI_FORMAT_D32_FLOAT;
        td.BindFlags = D3D11_BIND_DEPTH_STENCIL;
        hr = dev_->CreateTexture2D(&td, nullptr, &depth_);
    }
    if (FAILED(hr) || FAILED(dev_->CreateDepthStencilView(depth_.Get(), &dvd, &dsv_))) return failed("depth buffer");

    td.Format = sceneFormat_;
    td.SampleDesc.Count = 1;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    if (samples_ > 1) {
        if (FAILED(dev_->CreateTexture2D(&td, nullptr, &resolved_)) || FAILED(dev_->CreateShaderResourceView(resolved_.Get(), nullptr, &frameSrv_)))
            return failed("anti-aliased frame's flat copy");
    } else if (FAILED(dev_->CreateShaderResourceView(color_.Get(), nullptr, &frameSrv_))) {
        return failed("frame's texture view");
    }
    // for reading the frame as shown (captures)
    td.Width = (UINT)width;
    td.Height = (UINT)height;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.Usage = D3D11_USAGE_STAGING;
    td.BindFlags = 0;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    dev_->CreateTexture2D(&td, nullptr, &staging_);

    if (post_) {
        bool ok = MakeTarget(out_, width, height, DXGI_FORMAT_B8G8R8A8_UNORM);
        if (ok && (sw != width || sh != height || set_.deband)) ok = MakeTarget(prep_, width, height, DXGI_FORMAT_R10G10B10A2_UNORM);
        if (!ok) {
            LOGE("d3d11: the picture options are off: their pictures could not be created");
            post_ = false;
            return CreateTargets(width, height);
        }
        if (wantAo)
            aoOn_ = MakeTarget(dist_, width, height, DXGI_FORMAT_R32_FLOAT) && MakeTarget(aoA_, width, height, DXGI_FORMAT_R8_UNORM) &&
                    MakeTarget(aoB_, width, height, DXGI_FORMAT_R8_UNORM);
        if (set_.bloom > 0.0f) {
            // halved until the smallest is some 20 to 40 pixels high, so the glow reaches as far at any resolution
            int levels = std::clamp((int)std::floor(std::log2(height / 20.0)), 3, 8);
            bloom_.resize(levels);
            bloomOn_ = true;
            for (int i = 0; i < levels && bloomOn_; ++i)
                bloomOn_ = MakeTarget(bloom_[i], std::max(1, width >> (i + 1)), std::max(1, height >> (i + 1)), DXGI_FORMAT_R11G11B10_FLOAT);
            if (!bloomOn_) bloom_.clear();
        }
    }

    rw_ = width;
    rh_ = height;
    sw_ = sw;
    sh_ = sh;
    const float black[4] = {0, 0, 0, 1};
    ctx_->ClearRenderTargetView(rtv_.Get(), black);
    if (post_) ctx_->ClearRenderTargetView(out_.rtv.Get(), black);
    ctx_->ClearDepthStencilView(dsv_.Get(), D3D11_CLEAR_DEPTH, 1.0f, 0);
    frameResolved_ = false;
    sceneDirty_ = false;
    cbValid_ = false;
    LOGI("d3d11: frame %dx%d for the game's %dx%d, %d sample%s per pixel", width, height, fw_, fh_, samples_, samples_ == 1 ? "" : "s");
    if (post_)
        LOGI("d3d11: picture options: 3D view drawn at %dx%d%s%s%s%s", sw, sh, set_.deband ? ", debanding" : "", aoOn_ ? ", ambient occlusion" : "",
             bloomOn_ ? ", glow" : "", set_.sharpen > 0.0f ? ", sharpening" : "");
    return true;
}

TextureId D3D11Backend::CreateTexture(int width, int height) {
    if (width <= 0 || height <= 0) return 0;
    Tex t;
    t.w = width;
    t.h = height;
    t.mips = set_.mipmaps;
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = (UINT)width;
    td.Height = (UINT)height;
    td.MipLevels = t.mips ? 0 : 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | (t.mips ? D3D11_BIND_RENDER_TARGET : 0);
    td.MiscFlags = t.mips ? D3D11_RESOURCE_MISC_GENERATE_MIPS : 0;
    if (FAILED(dev_->CreateTexture2D(&td, nullptr, &t.tex)) || FAILED(dev_->CreateShaderResourceView(t.tex.Get(), nullptr, &t.srv))) {
        LOGE("d3d11: cannot create a %dx%d texture", width, height);
        return 0;
    }
    t.used = true;
    for (size_t i = 0; i < textures_.size(); ++i) {
        if (!textures_[i].used) {
            textures_[i] = t;
            return (TextureId)(i + 1);
        }
    }
    textures_.push_back(t);
    return (TextureId)textures_.size();
}

void D3D11Backend::UpdateTexture(TextureId id, const uint32_t* bgra, int pitchBytes) {
    if (id == 0 || id > textures_.size() || !textures_[id - 1].used) return;
    Flush();   // primitives already queued must still see the old contents
    Tex& t = textures_[id - 1];
    ctx_->UpdateSubresource(t.tex.Get(), 0, nullptr, bgra, (UINT)pitchBytes, 0);
    if (t.mips) ctx_->GenerateMips(t.srv.Get());
}

void D3D11Backend::DestroyTexture(TextureId id) {
    if (id == 0 || id > textures_.size() || !textures_[id - 1].used) return;
    Flush();
    textures_[id - 1] = Tex();
    haveApplied_ = false;
}

// A rectangle given in the game's pixels, in a picture of tw x th that holds the frame (the
// picture may be larger than the game's resolution, and the game's frame may sit in a part of it).
D3D11_RECT D3D11Backend::GameRectIn(const RECT& r, int tw, int th) const {
    double ox = boxed_ ? box_.x * tw : 0.0, oy = boxed_ ? box_.y * th : 0.0;
    double sx = (boxed_ ? box_.w : 1.0) * tw / fw_, sy = (boxed_ ? box_.h : 1.0) * th / fh_;
    return D3D11_RECT{(LONG)std::floor(ox + r.left * sx), (LONG)std::floor(oy + r.top * sy), (LONG)std::ceil(ox + r.right * sx), (LONG)std::ceil(oy + r.bottom * sy)};
}

// With the picture options on, a colour clear goes to the 3D view and to the frame as shown:
// the game clears the frame when it is about to draw 2D only, and that must not wait for 3D.
void D3D11Backend::Clear(const RECT* rect, bool color, uint32_t argb, bool depth, float z) {
    if (!color_) return;
    Flush();
    frameResolved_ = false;
    RECT full = {0, 0, fw_, fh_};
    bool whole = !rect || (rect->left <= 0 && rect->top <= 0 && rect->right >= fw_ && rect->bottom >= fh_);
    float c[4];
    ColorToFloat(argb, c);
    c[3] = 1.0f;
    if ((whole && !boxed_) || !ctx1_) {
        if (!(whole && !boxed_)) {
            static bool warned = false;
            if (!warned) {
                warned = true;
                LOGI("d3d11: partial clears need Direct3D 11.1; clearing the whole frame instead");
            }
        }
        if (color) {
            ctx_->ClearRenderTargetView(rtv_.Get(), c);
            if (post_) ctx_->ClearRenderTargetView(out_.rtv.Get(), c);
        }
        if (depth) ctx_->ClearDepthStencilView(dsv_.Get(), D3D11_CLEAR_DEPTH, z, 0);
        return;
    }
    RECT r = full;
    if (!whole && !IntersectRect(&r, rect, &full)) return;
    D3D11_RECT dr = GameRectIn(r, sw_, sh_);
    if (color) {
        ctx1_->ClearView(rtv_.Get(), c, &dr, 1);
        if (post_) {
            D3D11_RECT fr = GameRectIn(r, rw_, rh_);
            ctx1_->ClearView(out_.rtv.Get(), c, &fr, 1);
        }
    }
    if (depth) {
        const float zc[4] = {z, 0, 0, 0};
        ctx1_->ClearView(dsv_.Get(), zc, &dr, 1);
    }
}

D3D11_VIEWPORT D3D11Backend::SceneViewport() const {
    // vertices stay in the game's pixels (see scene_vs); the viewport stretches them over the frame or the box
    if (!boxed_) return D3D11_VIEWPORT{0.0f, 0.0f, (float)sw_, (float)sh_, 0.0f, 1.0f};
    return D3D11_VIEWPORT{box_.x * sw_, box_.y * sh_, box_.w * sw_, box_.h * sh_, 0.0f, 1.0f};
}

void D3D11Backend::SetSceneBox(const FrameRectF* box) {
    if (!color_) return;
    bool on = box != nullptr;
    bool same = on == boxed_ && (!on || memcmp(box, &box_, sizeof(box_)) == 0);
    if (!same) {
        Flush();
        boxed_ = on;
        if (on) box_ = *box;
        if (pipe_ == Pipe::Scene) {
            D3D11_VIEWPORT vp = SceneViewport();
            ctx_->RSSetViewports(1, &vp);
        }
    }
    if (!on || !ctx1_) return;
    // black beside the rectangle (every frame: the game only clears its own frame)
    Flush();
    frameResolved_ = false;
    auto blackBeside = [&](ID3D11RenderTargetView* target, LONG w, LONG h) {
        LONG x0 = (LONG)std::floor(box_.x * w), y0 = (LONG)std::floor(box_.y * h);
        LONG x1 = (LONG)std::ceil((box_.x + box_.w) * w), y1 = (LONG)std::ceil((box_.y + box_.h) * h);
        D3D11_RECT bars[4];
        UINT n = 0;
        if (x0 > 0) bars[n++] = {0, 0, x0, h};
        if (x1 < w) bars[n++] = {x1, 0, w, h};
        if (y0 > 0) bars[n++] = {x0, 0, x1, y0};
        if (y1 < h) bars[n++] = {x0, y1, x1, h};
        const float black[4] = {0, 0, 0, 1};
        if (n) ctx1_->ClearView(target, black, bars, n);
    };
    blackBeside(rtv_.Get(), sw_, sh_);
    if (post_ && out_.rtv) blackBeside(out_.rtv.Get(), rw_, rh_);   // the frame as shown keeps its own picture of it
}

void D3D11Backend::Draw(const DrawState& state, const Vertex* vertices, int count) {
    if (count <= 0 || !color_) return;
    if (!batch_.empty() && (memcmp(&state, &batchState_, sizeof(DrawState)) != 0 || (int)batch_.size() + count > kMaxBatchVertices)) Flush();
    if (batch_.empty()) batchState_ = state;
    while (count > kMaxBatchVertices) {   // very large single calls: split on a multiple of 6 (whole triangles, lines)
        int n = kMaxBatchVertices - kMaxBatchVertices % 6;
        batch_.assign(vertices, vertices + n);
        Flush();
        batchState_ = state;
        vertices += n;
        count -= n;
    }
    batch_.insert(batch_.end(), vertices, vertices + count);
}

ID3D11BlendState* D3D11Backend::BlendFor(const DrawState& s) {
    uint32_t key = s.blendEnable ? (1u | (uint32_t)s.srcBlend << 8 | (uint32_t)s.dstBlend << 16) : 0;
    auto it = blends_.find(key);
    if (it != blends_.end()) return it->second.Get();
    D3D11_BLEND_DESC d = {};
    auto& rt = d.RenderTarget[0];
    rt.BlendEnable = s.blendEnable ? TRUE : FALSE;
    rt.SrcBlend = MapBlend(s.srcBlend, false);
    rt.DestBlend = MapBlend(s.dstBlend, false);
    rt.BlendOp = D3D11_BLEND_OP_ADD;
    rt.SrcBlendAlpha = MapBlend(s.srcBlend, true);
    rt.DestBlendAlpha = MapBlend(s.dstBlend, true);
    rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
    rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    ComPtr<ID3D11BlendState> st;
    dev_->CreateBlendState(&d, &st);
    blends_[key] = st;
    return st.Get();
}

ID3D11DepthStencilState* D3D11Backend::DepthFor(const DrawState& s) {
    uint32_t key = s.zEnable ? (1u | (uint32_t)s.zWrite << 1 | (uint32_t)s.zFunc << 8) : 0;
    auto it = depths_.find(key);
    if (it != depths_.end()) return it->second.Get();
    D3D11_DEPTH_STENCIL_DESC d = {};
    d.DepthEnable = s.zEnable ? TRUE : FALSE;
    d.DepthWriteMask = s.zEnable && s.zWrite ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
    d.DepthFunc = s.zFunc >= 1 && s.zFunc <= 8 ? (D3D11_COMPARISON_FUNC)s.zFunc : D3D11_COMPARISON_LESS_EQUAL;   // same numbering as D3DCMP_*
    ComPtr<ID3D11DepthStencilState> st;
    dev_->CreateDepthStencilState(&d, &st);
    depths_[key] = st;
    return st.Get();
}

ID3D11RasterizerState* D3D11Backend::RasterFor(const DrawState& s) {
    uint32_t key = s.cullMode;
    auto it = rasters_.find(key);
    if (it != rasters_.end()) return it->second.Get();
    D3D11_RASTERIZER_DESC d = {};
    d.FillMode = D3D11_FILL_SOLID;
    // Winding is judged in screen space, as Direct3D 6 does: D3DCULL_CCW (3) drops counter-clockwise triangles.
    d.CullMode = s.cullMode == 3 ? D3D11_CULL_BACK : s.cullMode == 2 ? D3D11_CULL_FRONT : D3D11_CULL_NONE;
    d.FrontCounterClockwise = FALSE;
    d.DepthClipEnable = FALSE;   // the game clips to its own near and far planes; z is clamped in the vertex shader
    d.MultisampleEnable = samples_ > 1 ? TRUE : FALSE;
    d.AntialiasedLineEnable = FALSE;
    ComPtr<ID3D11RasterizerState> st;
    dev_->CreateRasterizerState(&d, &st);
    rasters_[key] = st;
    return st.Get();
}

ID3D11SamplerState* D3D11Backend::SamplerFor(const DrawState& s, bool hasMips) {
    bool minLinear = s.minFilter >= 2, magLinear = s.magFilter >= 2;
    int mip = hasMips ? (s.mipFilter >= 3 ? 2 : s.mipFilter == 2 ? 1 : (set_.mipmaps ? 2 : 0)) : 0;   // 0 none, 1 nearest, 2 linear
    bool aniso = set_.anisotropy > 1 && minLinear && magLinear;
    uint32_t key = (minLinear ? 1u : 0) | (magLinear ? 2u : 0) | (uint32_t)mip << 2 | (aniso ? 16u : 0) | (uint32_t)s.addressU << 8 | (uint32_t)s.addressV << 12;
    auto it = samplers_.find(key);
    if (it != samplers_.end()) return it->second.Get();
    D3D11_SAMPLER_DESC d = {};
    if (aniso) {
        d.Filter = D3D11_FILTER_ANISOTROPIC;
        d.MaxAnisotropy = (UINT)std::clamp(set_.anisotropy, 2, 16);
    } else {
        int f = (minLinear ? 0x10 : 0) | (magLinear ? 0x4 : 0) | (mip == 2 ? 0x1 : 0);   // D3D11_FILTER bit layout
        d.Filter = (D3D11_FILTER)f;
        d.MaxAnisotropy = 1;
    }
    d.AddressU = MapAddress(s.addressU);
    d.AddressV = MapAddress(s.addressV);
    d.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
    d.ComparisonFunc = D3D11_COMPARISON_NEVER;
    d.MinLOD = 0;
    d.MaxLOD = mip == 0 ? 0.0f : D3D11_FLOAT32_MAX;
    ComPtr<ID3D11SamplerState> st;
    dev_->CreateSamplerState(&d, &st);
    samplers_[key] = st;
    return st.Get();
}

void D3D11Backend::UseScenePipeline() {
    if (pipe_ == Pipe::Scene) return;
    pipe_ = Pipe::Scene;
    haveApplied_ = false;
    ID3D11ShaderResourceView* none = nullptr;
    ctx_->PSSetShaderResources(0, 1, &none);
    ctx_->OMSetRenderTargets(1, rtv_.GetAddressOf(), dsv_.Get());
    D3D11_VIEWPORT vp = SceneViewport();
    ctx_->RSSetViewports(1, &vp);
    ctx_->IASetInputLayout(layout_.Get());
    UINT stride = sizeof(Vertex), offset = 0;
    ctx_->IASetVertexBuffers(0, 1, vb_.GetAddressOf(), &stride, &offset);
    ctx_->VSSetShader(sceneVs_.Get(), nullptr, 0);
    ctx_->PSSetShader(scenePs_.Get(), nullptr, 0);
    ctx_->VSSetConstantBuffers(0, 1, drawCb_.GetAddressOf());
    ctx_->PSSetConstantBuffers(0, 1, drawCb_.GetAddressOf());
}

void D3D11Backend::ApplyState(const DrawState& s) {
    const Tex* tex = nullptr;
    if (s.texture != 0) {
        if (s.texture <= textures_.size() && textures_[s.texture - 1].used) tex = &textures_[s.texture - 1];
        else if (unknownTextureWarnings_++ < 4) LOGI("d3d11: draw with unknown texture id %u", (unsigned)s.texture);
    }
    if (!haveApplied_ || memcmp(&s, &applied_, sizeof(DrawState)) != 0) {
        const float factor[4] = {0, 0, 0, 0};
        ctx_->OMSetBlendState(BlendFor(s), factor, 0xFFFFFFFF);
        ctx_->OMSetDepthStencilState(DepthFor(s), 0);
        ctx_->RSSetState(RasterFor(s));
        ctx_->IASetPrimitiveTopology(s.topology == (uint8_t)Topology::Lines    ? D3D11_PRIMITIVE_TOPOLOGY_LINELIST
                                     : s.topology == (uint8_t)Topology::Points ? D3D11_PRIMITIVE_TOPOLOGY_POINTLIST
                                                                               : D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ID3D11ShaderResourceView* srv = tex ? tex->srv.Get() : nullptr;
        ctx_->PSSetShaderResources(0, 1, &srv);
        ID3D11SamplerState* samp = SamplerFor(s, tex && tex->mips);
        ctx_->PSSetSamplers(0, 1, &samp);
        applied_ = s;
        haveApplied_ = true;
    }

    DrawCB cb = {};
    ColorToFloat(s.fogColor, cb.fogColor);
    ColorToFloat(s.textureFactor, cb.texFactor);
    cb.invFrameSize[0] = 1.0f / (float)fw_;
    cb.invFrameSize[1] = 1.0f / (float)fh_;
    cb.zOffset = (float)s.zBias * set_.zBiasUnit;
    cb.alphaRef = s.alphaRef / 255.0f;
    cb.colorOp = s.colorOp;
    cb.colorArg1 = s.colorArg1;
    cb.colorArg2 = s.colorArg2;
    cb.alphaOp = s.alphaOp;
    cb.alphaArg1 = s.alphaArg1;
    cb.alphaArg2 = s.alphaArg2;
    cb.alphaFunc = s.alphaFunc;
    bool smooth = set_.smoothTextures && tex && s.magFilter >= 2;   // only where the game asks for filtered enlargement
    if (smooth) SizeOf(cb.texSize, tex->w, tex->h);
    cb.flags = (tex ? FLAG_TEXTURE : 0) | (s.fogEnable ? FLAG_FOG : 0) | (s.specularEnable ? FLAG_SPECULAR : 0) | (s.flatShade ? FLAG_FLAT : 0) |
               (s.alphaTestEnable ? FLAG_ALPHATEST : 0) | (s.colorKeyEnable && tex ? FLAG_COLORKEY : 0) | (smooth ? FLAG_SMOOTHMAG : 0);
    if (!cbValid_ || memcmp(&cb, &cbShadow_, sizeof(cb)) != 0) {
        D3D11_MAPPED_SUBRESOURCE m;
        if (SUCCEEDED(ctx_->Map(drawCb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
            memcpy(m.pData, &cb, sizeof(cb));
            ctx_->Unmap(drawCb_.Get(), 0);
            cbShadow_ = cb;
            cbValid_ = true;
        }
    }
}

void D3D11Backend::Flush() {
    if (batch_.empty()) return;
    int count = (int)batch_.size();
    UseScenePipeline();
    ApplyState(batchState_);

    D3D11_MAPPED_SUBRESOURCE m;
    D3D11_MAP mode = D3D11_MAP_WRITE_NO_OVERWRITE;
    if (vbPos_ + count > kVertexBufferVertices) {
        vbPos_ = 0;
        mode = D3D11_MAP_WRITE_DISCARD;
    }
    if (SUCCEEDED(ctx_->Map(vb_.Get(), 0, mode, 0, &m))) {
        memcpy((BYTE*)m.pData + (size_t)vbPos_ * sizeof(Vertex), batch_.data(), (size_t)count * sizeof(Vertex));
        ctx_->Unmap(vb_.Get(), 0);
        ctx_->Draw((UINT)count, (UINT)vbPos_);
        vbPos_ += count;
    }
    if (post_) {
        if (hudThisFrame_) {
            // 3D after the frame's 2D: a picture inside a menu screen. FinishScene does its rectangle only.
            if (!late_) {
                late_ = true;
                lateX0_ = lateY0_ = 1.0e9f;
                lateX1_ = lateY1_ = -1.0e9f;
            }
            for (const Vertex& v : batch_) {
                lateX0_ = std::min(lateX0_, v.x);
                lateY0_ = std::min(lateY0_, v.y);
                lateX1_ = std::max(lateX1_, v.x);
                lateY1_ = std::max(lateY1_, v.y);
            }
            if (!warnedLate3d_) {
                warnedLate3d_ = true;
                LOGI("d3d11: the game drew 3D after its 2D in one frame (a picture inside a menu screen); it is finished on its own rectangle");
            }
        }
        sceneDirty_ = true;
        if (batchState_.fogEnable) hazeColor_ = batchState_.fogColor;
        if (aoOn_ && batchState_.zEnable && batchState_.zWrite) {
            // for FinishScene: how this frame's depth values go with distance
            for (const Vertex& v : batch_) {
                if (!(v.rhw > 0.0f) || !(v.z > 0.0f) || !(v.z < 1.0f)) continue;
                double w = 1.0 / v.rhw, y = (double)v.z * v.z;
                fitN_ += 1.0;
                fitW_ += w;
                fitY_ += y;
                fitWW_ += w * w;
                fitWY_ += w * y;
            }
        }
    }
    batch_.clear();
    frameResolved_ = false;
}

void D3D11Backend::Overlay(const uint32_t* pixels, int pitchBytes, const RECT* rects, int count, const FrameRectF* place) {
    if (!color_ || count <= 0) return;
    Flush();
    FinishScene();   // the 3D view is complete: from here on the game draws over it
    hudThisFrame_ = true;
    frameResolved_ = false;
    for (int i = 0; i < count; ++i) {
        const RECT& r = rects[i];
        D3D11_BOX box = {(UINT)r.left, (UINT)r.top, 0, (UINT)r.right, (UINT)r.bottom, 1};
        ctx_->UpdateSubresource(overlayTex_.Get(), 0, &box, (const BYTE*)pixels + (size_t)r.top * pitchBytes + (size_t)r.left * 4, (UINT)pitchBytes, 0);
    }

    // where the whole overlay goes, in frame pixels
    float dx0 = 0.0f, dy0 = 0.0f, dx1 = (float)rw_, dy1 = (float)rh_;
    if (place) {
        dx0 = place->x * rw_;
        dy0 = place->y * rh_;
        dx1 = dx0 + place->w * rw_;
        dy1 = dy0 + place->h * rh_;
    }
    bool exact = !place && rw_ == fw_ && rh_ == fh_;   // pixel for pixel: no filtering needed

    pipe_ = Pipe::Overlay;
    ctx_->OMSetRenderTargets(1, post_ ? out_.rtv.GetAddressOf() : rtv_.GetAddressOf(), nullptr);
    D3D11_VIEWPORT vp = {0.0f, 0.0f, (float)rw_, (float)rh_, 0.0f, 1.0f};
    ctx_->RSSetViewports(1, &vp);
    const float factor[4] = {0, 0, 0, 0};
    ctx_->OMSetBlendState(exact ? opaqueBlend_.Get() : premultBlend_.Get(), factor, 0xFFFFFFFF);
    ctx_->OMSetDepthStencilState(noDepth_.Get(), 0);
    ctx_->RSSetState(scissorRaster_.Get());
    ctx_->IASetInputLayout(nullptr);
    ctx_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    ctx_->VSSetShader(quadVs_.Get(), nullptr, 0);
    ctx_->PSSetShader(exact ? overlayPs_.Get() : overlayScaledPs_.Get(), nullptr, 0);
    D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(ctx_->Map(quadCb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
        const QuadCB q = {{-1.0f, 1.0f, 1.0f, -1.0f}, {0.0f, 0.0f, 1.0f, 1.0f}};
        memcpy(m.pData, &q, sizeof(q));
        ctx_->Unmap(quadCb_.Get(), 0);
    }
    ctx_->VSSetConstantBuffers(0, 1, quadCb_.GetAddressOf());
    ctx_->PSSetShaderResources(0, 1, overlaySrv_.GetAddressOf());

    if (exact) {
        for (int i = 0; i < count; ++i) {
            D3D11_RECT sr = {rects[i].left, rects[i].top, rects[i].right, rects[i].bottom};
            ctx_->RSSetScissorRects(1, &sr);
            ctx_->Draw(4, 0);
        }
    } else {
        if (SUCCEEDED(ctx_->Map(overlayCb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
            const OverlayCB o = {{dx0, dy0, dx1, dy1}, {(float)fw_, (float)fh_}, std::clamp(set_.overlaySharpness, 0.0f, 1.0f), 0.0f};
            memcpy(m.pData, &o, sizeof(o));
            ctx_->Unmap(overlayCb_.Get(), 0);
        }
        ctx_->PSSetConstantBuffers(0, 1, overlayCb_.GetAddressOf());
        cbValid_ = false;
        // One pass over the area the rectangles cover (plus the filter's reach), so that no frame
        // pixel is blended twice where rectangles touch. The texture holds the fill value
        // everywhere else, which the shader skips.
        LONG x0 = rects[0].left, y0 = rects[0].top, x1 = rects[0].right, y1 = rects[0].bottom;
        for (int i = 1; i < count; ++i) {
            x0 = std::min(x0, rects[i].left);
            y0 = std::min(y0, rects[i].top);
            x1 = std::max(x1, rects[i].right);
            y1 = std::max(y1, rects[i].bottom);
        }
        float sx = (dx1 - dx0) / fw_, sy = (dy1 - dy0) / fh_;
        D3D11_RECT sr = {(LONG)std::floor(dx0 + (x0 - 1) * sx), (LONG)std::floor(dy0 + (y0 - 1) * sy), (LONG)std::ceil(dx0 + (x1 + 1) * sx),
                         (LONG)std::ceil(dy0 + (y1 + 1) * sy)};
        sr.left = std::max<LONG>(sr.left, 0);
        sr.top = std::max<LONG>(sr.top, 0);
        sr.right = std::min<LONG>(sr.right, rw_);
        sr.bottom = std::min<LONG>(sr.bottom, rh_);
        if (sr.right > sr.left && sr.bottom > sr.top) {
            ctx_->RSSetScissorRects(1, &sr);
            ctx_->Draw(4, 0);
        }
    }

    // Put the fill value back, so the texture only ever holds what the game drew since the last overlay.
    ID3D11ShaderResourceView* none = nullptr;
    ctx_->PSSetShaderResources(0, 1, &none);
    if (ctx1_) {
        const float untouched[4] = {0, 0, 0, 1};
        ctx1_->ClearView(overlayRtv_.Get(), untouched, rects, (UINT)count);
    } else {
        if (keyFill_.empty()) keyFill_.assign((size_t)fw_ * fh_, kOverlayUntouched);
        for (int i = 0; i < count; ++i) {
            const RECT& r = rects[i];
            D3D11_BOX box = {(UINT)r.left, (UINT)r.top, 0, (UINT)r.right, (UINT)r.bottom, 1};
            ctx_->UpdateSubresource(overlayTex_.Get(), 0, &box, keyFill_.data(), (UINT)fw_ * 4, 0);
        }
    }
    pipe_ = Pipe::None;
}

// One pass of the finishing chain: a rectangle over the whole of `to`, drawn with `ps` from up to
// three textures; srcW x srcH is the size of the first.
void D3D11Backend::RunPass(const Target& to, ID3D11PixelShader* ps, PostCB& cb, int srcW, int srcH, ID3D11ShaderResourceView* s0, ID3D11ShaderResourceView* s1,
                           ID3D11ShaderResourceView* s2, const D3D11_RECT* scissor) {
    ID3D11ShaderResourceView* none[3] = {nullptr, nullptr, nullptr};
    ctx_->PSSetShaderResources(0, 3, none);   // one pass's target is the next one's texture, and the other way round
    ctx_->OMSetRenderTargets(1, to.rtv.GetAddressOf(), nullptr);
    D3D11_VIEWPORT vp = {0.0f, 0.0f, (float)to.w, (float)to.h, 0.0f, 1.0f};
    ctx_->RSSetViewports(1, &vp);
    D3D11_RECT all = {0, 0, to.w, to.h};
    ctx_->RSSetScissorRects(1, scissor ? scissor : &all);
    SizeOf(cb.srcSize, srcW, srcH);
    D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(ctx_->Map(postCb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
        memcpy(m.pData, &cb, sizeof(cb));
        ctx_->Unmap(postCb_.Get(), 0);
    }
    ctx_->PSSetShader(ps, nullptr, 0);
    ID3D11ShaderResourceView* srvs[3] = {s0, s1, s2};
    ctx_->PSSetShaderResources(0, 3, srvs);
    ctx_->Draw(4, 0);
}

// The optional picture passes. Called when the game has drawn all of a frame's 3D: as it starts
// on the 2D (Overlay), or at the end of a frame that has none. The 3D view goes through the
// passes that are switched on and lands in out_, the frame as shown; the 2D is then laid over
// that, so the HUD and menus are never touched by any of it. A frame without 3D never comes here.
//
//   prep    the view brought to the frame's size (supersampling) and debanded
//   dist    the depth buffer as distance from the viewer         \  ambient
//   ao      occlusion from that, then smoothed across and down   /  occlusion
//   bloom   bright parts picked out, blurred down and back up a chain of smaller pictures
//   final   sharpening, occlusion, glow, brightness / contrast / saturation, dither
void D3D11Backend::FinishScene() {
    if (!post_ || !sceneDirty_) return;
    sceneDirty_ = false;

    // 3D drawn after the frame's 2D is a small view of its own inside a menu screen: the item a
    // hangar's computer shows, which the game draws over that screen's picture. The 2D already in
    // the frame has to stay, so only the rectangle that 3D covers is finished; and what lies
    // around it in the view's own picture, left there by earlier frames, is kept out of the
    // passes that look around a pixel.
    const bool late = late_;
    late_ = false;
    D3D11_RECT lateRect = {};
    if (late) {
        // Its edges in the frame's pixels. The game counts a pixel's centre as a whole number, the
        // frame as a half: see scene_vs.
        double ox = boxed_ ? box_.x * rw_ : 0.0, oy = boxed_ ? box_.y * rh_ : 0.0;
        double sx = (boxed_ ? box_.w : 1.0) * rw_ / fw_, sy = (boxed_ ? box_.h : 1.0) * rh_ / fh_;
        double l = ox + (lateX0_ + 0.5) * sx, t = oy + (lateY0_ + 0.5) * sy, r = ox + (lateX1_ + 0.5) * sx, b = oy + (lateY1_ + 0.5) * sy;
        if (samples_ > 1 || sw_ != rw_ || sh_ != rh_) {
            // Several samples to a frame pixel: a pixel on the edge is part this 3D and part the
            // view's older picture. Only the pixels wholly inside are taken, and the 2D stays on
            // the rest, a line less than one pixel thin.
            lateRect = {(LONG)std::ceil(l - 0.001), (LONG)std::ceil(t - 0.001), (LONG)std::floor(r + 0.001), (LONG)std::floor(b + 0.001)};
        } else {
            // one sample: the pixels whose centre is inside, which are the ones that were drawn
            lateRect = {(LONG)std::ceil(l - 0.501), (LONG)std::ceil(t - 0.501), (LONG)std::ceil(r - 0.501), (LONG)std::ceil(b - 0.501)};
        }
        lateRect.left = std::max<LONG>(lateRect.left, 0);
        lateRect.top = std::max<LONG>(lateRect.top, 0);
        lateRect.right = std::min<LONG>(lateRect.right, rw_);
        lateRect.bottom = std::min<LONG>(lateRect.bottom, rh_);
        if (lateRect.right <= lateRect.left || lateRect.bottom <= lateRect.top) return;
    }
    pipe_ = Pipe::None;

    ID3D11ShaderResourceView* none[3] = {nullptr, nullptr, nullptr};
    ctx_->PSSetShaderResources(0, 3, none);
    ctx_->OMSetRenderTargets(0, nullptr, nullptr);
    if (samples_ > 1) ctx_->ResolveSubresource(resolved_.Get(), 0, color_.Get(), 0, sceneFormat_);

    const float factor[4] = {0, 0, 0, 0};
    ctx_->OMSetBlendState(opaqueBlend_.Get(), factor, 0xFFFFFFFF);
    ctx_->OMSetDepthStencilState(noDepth_.Get(), 0);
    ctx_->RSSetState(scissorRaster_.Get());
    ctx_->IASetInputLayout(nullptr);
    ctx_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    ctx_->VSSetShader(quadVs_.Get(), nullptr, 0);
    D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(ctx_->Map(quadCb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
        const QuadCB q = {{-1.0f, 1.0f, 1.0f, -1.0f}, {0.0f, 0.0f, 1.0f, 1.0f}};
        memcpy(m.pData, &q, sizeof(q));
        ctx_->Unmap(quadCb_.Get(), 0);
    }
    ctx_->VSSetConstantBuffers(0, 1, quadCb_.GetAddressOf());
    ctx_->PSSetConstantBuffers(0, 1, postCb_.GetAddressOf());
    ID3D11SamplerState* samp = linearSampler_.Get();
    ctx_->PSSetSamplers(0, 1, &samp);

    // where the 3D view is in the frame: all of it, or the menus' rectangle (SetSceneBox)
    float x0 = boxed_ ? box_.x * rw_ : 0.0f, y0 = boxed_ ? box_.y * rh_ : 0.0f;
    float x1 = boxed_ ? x0 + box_.w * rw_ : (float)rw_, y1 = boxed_ ? y0 + box_.h * rh_ : (float)rh_;
    if (late) {
        x0 = (float)lateRect.left;
        y0 = (float)lateRect.top;
        x1 = (float)lateRect.right;
        y1 = (float)lateRect.bottom;
    }
    const D3D11_RECT view = {(LONG)std::floor(x0), (LONG)std::floor(y0), (LONG)std::ceil(x1), (LONG)std::ceil(y1)};
    bool enlarged = sw_ != rw_ || sh_ != rh_;

    PostCB cb = {};
    SizeOf(cb.sceneSize, sw_, sh_);
    SizeOf(cb.outSize, rw_, rh_);
    cb.viewRect[0] = x0;
    cb.viewRect[1] = y0;
    cb.viewRect[2] = x1;
    cb.viewRect[3] = y1;
    cb.colorParams[0] = 1.0f / std::clamp(set_.brightness, 0.25f, 4.0f);
    cb.colorParams[1] = std::clamp(set_.contrast, 0.0f, 3.0f);
    cb.colorParams[2] = std::clamp(set_.saturation, 0.0f, 3.0f);
    cb.colorParams[3] = std::clamp(set_.sharpen, 0.0f, 1.0f);
    cb.misc[0] = enlarged ? 1.0f : 0.0f;
    cb.misc[1] = set_.deband ? kDebandThreshold : 0.0f;
    cb.misc[2] = set_.deband ? 1.0f : 0.0f;
    cb.misc[3] = (float)set_.pictureView;

    ID3D11ShaderResourceView* scene = frameSrv_.Get();
    ID3D11ShaderResourceView* shown = scene;   // the view at the frame's size
    if (prep_.rtv) {
        RunPass(prep_, prepPs_.Get(), cb, sw_, sh_, scene);
        shown = prep_.srv.Get();
    }

    // Ambient occlusion needs every pixel's place in space, which takes its distance from the
    // viewer. The depth buffer holds the game's own depth values, and those turn out to be
    //     depth = sqrt((distance - near) * k)
    // with a k that changes with the place (a hangar, open air) but holds for a whole frame. Each
    // vertex brings both numbers (its depth, and 1 / distance for perspective), so near and k are
    // read off each frame's vertices as the straight line through (distance, depth squared).
    bool ao = false;
    if (aoOn_) {
        double den = fitN_ * fitWW_ - fitW_ * fitW_;
        if (fitN_ >= 12.0 && den > 1e-12) {
            double k = (fitN_ * fitWY_ - fitW_ * fitY_) / den, c = (fitY_ - k * fitW_) / fitN_;
            if (k > 1e-9) {
                fitNear_ = (float)(-c / k);
                fitScale_ = (float)(1.0 / k);
            }
        }
        fitN_ = fitW_ = fitY_ = fitWW_ = fitWY_ = 0.0;
        ao = fitScale_ > 0.0f;   // else: no frame has said yet
    }
    if (ao) {
        // The game's view scales (patches.cpp) for a view of w x h pixels: 1.28 x h down and
        // 0.8 x w across, the latter narrowed by the wide-screen correction to what it is on a 4:3
        // frame of the same height.
        float fov = std::clamp(set_.fov, 0.25f, 4.0f);
        float reach = fitNear_ + fitScale_;   // where depth reaches 1
        cb.depthFit[0] = fitNear_;
        cb.depthFit[1] = fitScale_;
        float across = 0.8f * (x1 - x0);
        if (!boxed_ && set_.widescreenFix) across *= 4.0f * rh_ / (3.0f * rw_);
        cb.depthFit[2] = across / fov;
        cb.depthFit[3] = 1.28f * (y1 - y0) / fov;
        cb.aoParams[0] = std::clamp(set_.ambientOcclusion, 0.0f, 1.0f);
        cb.aoParams[1] = kAoRadius;
        cb.aoParams[2] = 0.18f * reach;   // fades out over this stretch: further off it would only darken the haze
        cb.aoParams[3] = 0.45f * reach;
        if (late) {
            const float sky[4] = {1.0e6f, 0, 0, 0};   // as far as the shading goes, nothing is beside the rectangle
            ctx_->ClearRenderTargetView(dist_.rtv.Get(), sky);
        }
        RunPass(dist_, samples_ > 1 ? linMsPs_.Get() : linPs_.Get(), cb, sw_, sh_, depthSrv_.Get(), nullptr, nullptr, late ? &view : nullptr);
        RunPass(aoA_, aoPs_.Get(), cb, rw_, rh_, dist_.srv.Get());
        cb.blurDir[0] = 1.0f;
        cb.blurDir[1] = 0.0f;
        RunPass(aoB_, aoBlurPs_.Get(), cb, rw_, rh_, aoA_.srv.Get(), dist_.srv.Get());
        cb.blurDir[0] = 0.0f;
        cb.blurDir[1] = 1.0f;
        RunPass(aoA_, aoBlurPs_.Get(), cb, rw_, rh_, aoB_.srv.Get(), dist_.srv.Get());
    }

    if (bloomOn_) {
        int levels = (int)bloom_.size();
        // What glows is what is clearly brighter than the sky, and the sky has the colour of the
        // game's haze: orange and bright by day, when only the brightest lights and shots stand
        // out against it; near black at night and indoors, when every lamp does.
        float haze[4];
        ColorToFloat(hazeColor_, haze);
        hazeColor_ = 0;   // a view drawn without haze (a hangar) has no sky to stay clear of
        float start = std::clamp(std::max(haze[0], std::max(haze[1], haze[2])) + 0.1f, kBloomFloor, 0.92f);
        float weights = 0.0f, weight = 1.0f;
        for (int i = 0; i < levels; ++i, weight *= kBloomSpread) weights += weight;
        cb.bloomParams[0] = start;
        cb.bloomParams[1] = std::min(start + kBloomKnee, 1.0f);
        cb.bloomParams[2] = std::clamp(set_.bloom, 0.0f, 1.0f) * kBloomGain / weights;
        cb.bloomParams[3] = 0.0f;
        if (late) {
            // only what is inside the rectangle glows: the first, smaller picture is black but for the pixels wholly within it
            const float black[4] = {0, 0, 0, 0};
            ctx_->ClearRenderTargetView(bloom_[0].rtv.Get(), black);
            const Target& b = bloom_[0];
            D3D11_RECT part = {(view.left * b.w + rw_ - 1) / rw_ + 1, (view.top * b.h + rh_ - 1) / rh_ + 1, view.right * b.w / rw_ - 1, view.bottom * b.h / rh_ - 1};
            if (part.right > part.left && part.bottom > part.top) RunPass(b, bloomPs_.Get(), cb, rw_, rh_, shown, nullptr, nullptr, &part);
        } else {
            RunPass(bloom_[0], bloomPs_.Get(), cb, rw_, rh_, shown);
        }
        cb.bloomParams[3] = 1.0f;
        for (int i = 1; i < levels; ++i) RunPass(bloom_[i], bloomPs_.Get(), cb, bloom_[i - 1].w, bloom_[i - 1].h, bloom_[i - 1].srv.Get());
        ctx_->OMSetBlendState(addBlend_.Get(), factor, 0xFFFFFFFF);
        cb.bloomParams[3] = 2.0f;
        cb.blurDir[2] = kBloomSpread;
        for (int i = levels - 2; i >= 0; --i) RunPass(bloom_[i], bloomPs_.Get(), cb, bloom_[i + 1].w, bloom_[i + 1].h, bloom_[i + 1].srv.Get());
        ctx_->OMSetBlendState(opaqueBlend_.Get(), factor, 0xFFFFFFFF);
    }
    if (!ao) cb.aoParams[0] = 0.0f;

    // the view's part of the frame only: beside the menus' rectangle the frame stays black
    if (boxed_ && !late) {
        const float black[4] = {0, 0, 0, 1};
        ctx_->ClearRenderTargetView(out_.rtv.Get(), black);
    }
    RunPass(out_, finalPs_.Get(), cb, rw_, rh_, shown, ao ? aoA_.srv.Get() : nullptr, bloomOn_ ? bloom_[0].srv.Get() : nullptr, &view);

    ctx_->PSSetShaderResources(0, 3, none);
    ctx_->OMSetRenderTargets(0, nullptr, nullptr);
}

void D3D11Backend::ResolveFrame() {
    if (post_) return;   // FinishScene does its own
    if (samples_ > 1 && !frameResolved_) {
        ID3D11ShaderResourceView* none = nullptr;
        ctx_->PSSetShaderResources(0, 1, &none);
        ctx_->ResolveSubresource(resolved_.Get(), 0, color_.Get(), 0, DXGI_FORMAT_B8G8R8A8_UNORM);
    }
    frameResolved_ = true;
}

PresentRect D3D11Backend::Present() {
    PresentRect out;
    if (!color_) return out;
    Flush();
    if (!EnsureBackBuffer()) return out;   // minimised: nothing to show
    FinishScene();
    ResolveFrame();

    // largest rectangle of the frame's shape that fits the window, centred
    double scale = std::min((double)swapW_ / rw_, (double)swapH_ / rh_);
    out.w = std::min(swapW_, (int)std::lround(rw_ * scale));
    out.h = std::min(swapH_, (int)std::lround(rh_ * scale));
    out.x = (swapW_ - out.w) / 2;
    out.y = (swapH_ - out.h) / 2;

    pipe_ = Pipe::Present;
    ctx_->OMSetRenderTargets(1, backRtv_.GetAddressOf(), nullptr);
    const float black[4] = {0, 0, 0, 1};
    if (out.w != swapW_ || out.h != swapH_) ctx_->ClearRenderTargetView(backRtv_.Get(), black);
    D3D11_VIEWPORT vp = {(float)out.x, (float)out.y, (float)out.w, (float)out.h, 0.0f, 1.0f};
    ctx_->RSSetViewports(1, &vp);
    const float factor[4] = {0, 0, 0, 0};
    ctx_->OMSetBlendState(opaqueBlend_.Get(), factor, 0xFFFFFFFF);
    ctx_->OMSetDepthStencilState(noDepth_.Get(), 0);
    ctx_->RSSetState(plainRaster_.Get());
    ctx_->IASetInputLayout(nullptr);
    ctx_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    ctx_->VSSetShader(quadVs_.Get(), nullptr, 0);
    ctx_->PSSetShader(presentPs_.Get(), nullptr, 0);
    D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(ctx_->Map(quadCb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
        const QuadCB q = {{-1.0f, 1.0f, 1.0f, -1.0f}, {0.0f, 0.0f, 1.0f, 1.0f}};
        memcpy(m.pData, &q, sizeof(q));
        ctx_->Unmap(quadCb_.Get(), 0);
    }
    ctx_->VSSetConstantBuffers(0, 1, quadCb_.GetAddressOf());
    ctx_->PSSetShaderResources(0, 1, post_ ? out_.srv.GetAddressOf() : frameSrv_.GetAddressOf());
    bool exact = out.w == rw_ && out.h == rh_;
    bool whole = out.w % rw_ == 0 && out.h % rh_ == 0;
    ID3D11SamplerState* samp = exact || (set_.sharpScaling && whole) ? pointSampler_.Get() : linearSampler_.Get();
    ctx_->PSSetSamplers(0, 1, &samp);
    ctx_->Draw(4, 0);
    ID3D11ShaderResourceView* none = nullptr;
    ctx_->PSSetShaderResources(0, 1, &none);

    HRESULT hr = swap_->Present(set_.vsync ? 1 : 0, !set_.vsync && tearing_ ? DXGI_PRESENT_ALLOW_TEARING : 0);
    if (FAILED(hr)) {
        static unsigned warned = 0;
        if (warned++ < 4) LOGE("d3d11: Present failed (%08X)", (unsigned)hr);
    }
    ctx_->OMSetRenderTargets(0, nullptr, nullptr);   // flip model: the back buffer must be unbound before the next frame
    pipe_ = Pipe::None;
    hudThisFrame_ = false;
    late_ = false;

    // the window changed size: keep the frame at the size it is shown at (the game redraws it every frame)
    int w, h;
    WantedRenderSize(w, h);
    if (w != rw_ || h != rh_) CreateTargets(w, h);
    return out;
}

bool D3D11Backend::ReadFrame(std::vector<uint32_t>& bgra, int& width, int& height) {
    if (!color_ || !staging_) return false;
    Flush();
    FinishScene();
    ResolveFrame();
    ctx_->CopyResource(staging_.Get(), post_ ? out_.tex.Get() : samples_ > 1 ? resolved_.Get() : color_.Get());
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(ctx_->Map(staging_.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
    bgra.resize((size_t)rw_ * rh_);
    for (int y = 0; y < rh_; ++y) memcpy(&bgra[(size_t)y * rw_], (const BYTE*)m.pData + (size_t)y * m.RowPitch, (size_t)rw_ * 4);
    ctx_->Unmap(staging_.Get(), 0);
    width = rw_;
    height = rh_;
    return true;
}

}  // namespace

Backend* CreateD3D11Backend() { return new D3D11Backend(); }

}  // namespace hw::gfx
