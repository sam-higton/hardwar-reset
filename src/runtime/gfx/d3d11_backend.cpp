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

#include "shaders/overlay_ps.h"
#include "shaders/overlay_scaled_ps.h"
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
};
static_assert(sizeof(DrawCB) == 80, "DrawCB layout");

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

enum : int32_t { FLAG_TEXTURE = 1, FLAG_FOG = 2, FLAG_SPECULAR = 4, FLAG_FLAT = 8, FLAG_ALPHATEST = 16, FLAG_COLORKEY = 32 };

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
    int rw_ = 0, rh_ = 0;   // the frame's resolution: what is drawn into and shown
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

bool D3D11Backend::CreateTargets(int width, int height) {
    Flush();
    ctx_->OMSetRenderTargets(0, nullptr, nullptr);
    pipe_ = Pipe::None;

    samples_ = 1;
    for (int s = std::clamp(set_.msaa, 1, 8); s > 1; s >>= 1) {
        UINT q = 0, qd = 0;
        if (SUCCEEDED(dev_->CheckMultisampleQualityLevels(DXGI_FORMAT_B8G8R8A8_UNORM, (UINT)s, &q)) && q > 0 &&
            SUCCEEDED(dev_->CheckMultisampleQualityLevels(DXGI_FORMAT_D32_FLOAT, (UINT)s, &qd)) && qd > 0) {
            samples_ = s;
            break;
        }
    }

    D3D11_TEXTURE2D_DESC td = {};
    td.Width = (UINT)width;
    td.Height = (UINT)height;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = (UINT)samples_;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | (samples_ == 1 ? D3D11_BIND_SHADER_RESOURCE : 0);
    color_.Reset(); depth_.Reset(); resolved_.Reset(); staging_.Reset();
    rtv_.Reset(); dsv_.Reset(); frameSrv_.Reset();
    if (FAILED(dev_->CreateTexture2D(&td, nullptr, &color_)) || FAILED(dev_->CreateRenderTargetView(color_.Get(), nullptr, &rtv_))) {
        LOGE("d3d11: cannot create the %dx%d frame (x%d)", width, height, samples_);
        return false;
    }
    td.Format = DXGI_FORMAT_D32_FLOAT;
    td.BindFlags = D3D11_BIND_DEPTH_STENCIL;
    if (FAILED(dev_->CreateTexture2D(&td, nullptr, &depth_)) || FAILED(dev_->CreateDepthStencilView(depth_.Get(), nullptr, &dsv_))) {
        LOGE("d3d11: cannot create the depth buffer");
        return false;
    }
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    if (samples_ > 1) {
        if (FAILED(dev_->CreateTexture2D(&td, nullptr, &resolved_)) || FAILED(dev_->CreateShaderResourceView(resolved_.Get(), nullptr, &frameSrv_)))
            return false;
    } else if (FAILED(dev_->CreateShaderResourceView(color_.Get(), nullptr, &frameSrv_))) {
        return false;
    }
    td.Usage = D3D11_USAGE_STAGING;
    td.BindFlags = 0;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    dev_->CreateTexture2D(&td, nullptr, &staging_);

    rw_ = width;
    rh_ = height;
    const float black[4] = {0, 0, 0, 1};
    ctx_->ClearRenderTargetView(rtv_.Get(), black);
    ctx_->ClearDepthStencilView(dsv_.Get(), D3D11_CLEAR_DEPTH, 1.0f, 0);
    frameResolved_ = false;
    cbValid_ = false;
    LOGI("d3d11: frame %dx%d for the game's %dx%d, %d sample%s per pixel", width, height, fw_, fh_, samples_, samples_ == 1 ? "" : "s");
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

void D3D11Backend::Clear(const RECT* rect, bool color, uint32_t argb, bool depth, float z) {
    if (!color_) return;
    Flush();
    frameResolved_ = false;
    RECT full = {0, 0, fw_, fh_};
    bool whole = !rect || (rect->left <= 0 && rect->top <= 0 && rect->right >= fw_ && rect->bottom >= fh_);
    float c[4];
    ColorToFloat(argb, c);
    c[3] = 1.0f;
    if (whole && !boxed_) {
        if (color) ctx_->ClearRenderTargetView(rtv_.Get(), c);
        if (depth) ctx_->ClearDepthStencilView(dsv_.Get(), D3D11_CLEAR_DEPTH, z, 0);
        return;
    }
    RECT r = full;
    if (!whole && !IntersectRect(&r, rect, &full)) return;
    if (ctx1_) {
        // the rectangle is in the game's pixels; the frame may be larger, and the game's frame may sit in a part of it
        double ox = boxed_ ? box_.x * rw_ : 0.0, oy = boxed_ ? box_.y * rh_ : 0.0;
        double sx = (boxed_ ? box_.w : 1.0) * rw_ / fw_, sy = (boxed_ ? box_.h : 1.0) * rh_ / fh_;
        D3D11_RECT dr = {(LONG)std::floor(ox + r.left * sx), (LONG)std::floor(oy + r.top * sy), (LONG)std::ceil(ox + r.right * sx), (LONG)std::ceil(oy + r.bottom * sy)};
        if (color) ctx1_->ClearView(rtv_.Get(), c, &dr, 1);
        if (depth) {
            const float zc[4] = {z, 0, 0, 0};
            ctx1_->ClearView(dsv_.Get(), zc, &dr, 1);
        }
    } else {
        static bool warned = false;
        if (!warned) {
            warned = true;
            LOGI("d3d11: partial clears need Direct3D 11.1; clearing the whole frame instead");
        }
        if (color) ctx_->ClearRenderTargetView(rtv_.Get(), c);
        if (depth) ctx_->ClearDepthStencilView(dsv_.Get(), D3D11_CLEAR_DEPTH, z, 0);
    }
}

D3D11_VIEWPORT D3D11Backend::SceneViewport() const {
    // vertices stay in the game's pixels (see scene_vs); the viewport stretches them over the frame or the box
    if (!boxed_) return D3D11_VIEWPORT{0.0f, 0.0f, (float)rw_, (float)rh_, 0.0f, 1.0f};
    return D3D11_VIEWPORT{box_.x * rw_, box_.y * rh_, box_.w * rw_, box_.h * rh_, 0.0f, 1.0f};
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
    LONG x0 = (LONG)std::floor(box_.x * rw_), y0 = (LONG)std::floor(box_.y * rh_);
    LONG x1 = (LONG)std::ceil((box_.x + box_.w) * rw_), y1 = (LONG)std::ceil((box_.y + box_.h) * rh_);
    D3D11_RECT bars[4];
    UINT n = 0;
    if (x0 > 0) bars[n++] = {0, 0, x0, rh_};
    if (x1 < rw_) bars[n++] = {x1, 0, rw_, rh_};
    if (y0 > 0) bars[n++] = {x0, 0, x1, y0};
    if (y1 < rh_) bars[n++] = {x0, y1, x1, rh_};
    const float black[4] = {0, 0, 0, 1};
    if (n) ctx1_->ClearView(rtv_.Get(), black, bars, n);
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
    cb.flags = (tex ? FLAG_TEXTURE : 0) | (s.fogEnable ? FLAG_FOG : 0) | (s.specularEnable ? FLAG_SPECULAR : 0) | (s.flatShade ? FLAG_FLAT : 0) |
               (s.alphaTestEnable ? FLAG_ALPHATEST : 0) | (s.colorKeyEnable && tex ? FLAG_COLORKEY : 0);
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
    batch_.clear();
    frameResolved_ = false;
}

void D3D11Backend::Overlay(const uint32_t* pixels, int pitchBytes, const RECT* rects, int count, const FrameRectF* place) {
    if (!color_ || count <= 0) return;
    Flush();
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
    ctx_->OMSetRenderTargets(1, rtv_.GetAddressOf(), nullptr);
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

void D3D11Backend::ResolveFrame() {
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
    ctx_->PSSetShaderResources(0, 1, frameSrv_.GetAddressOf());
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

    // the window changed size: keep the frame at the size it is shown at (the game redraws it every frame)
    int w, h;
    WantedRenderSize(w, h);
    if (w != rw_ || h != rh_) CreateTargets(w, h);
    return out;
}

bool D3D11Backend::ReadFrame(std::vector<uint32_t>& bgra, int& width, int& height) {
    if (!color_ || !staging_) return false;
    Flush();
    ResolveFrame();
    ctx_->CopyResource(staging_.Get(), samples_ > 1 ? resolved_.Get() : color_.Get());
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
