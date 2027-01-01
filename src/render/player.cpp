#include "player.h"

#include <algorithm>
#include <cstring>
#include <cwchar>

#include "common/log.h"
#ifdef HWRT_VULKAN
#include "vk/vk_renderer.h"
#endif

namespace hw::render {

using namespace gfx;
using namespace gfx::stream;

Backend* CreateBackend(const std::wstring& name) {
    if (_wcsicmp(name.c_str(), L"d3d11") == 0) return CreateD3D11Backend();
    if (_wcsicmp(name.c_str(), L"vulkan") == 0) {
#ifdef HWRT_VULKAN
        return CreateVulkanBackend();
#else
        LOGE("this build of the render helper has no Vulkan renderer");
        return nullptr;
#endif
    }
    LOGE("no renderer is called '%ls'", name.c_str());
    return nullptr;
}

bool ProbeGraphics(std::string* card, bool* rays, std::string* why) {
    *rays = false;
#ifdef HWRT_VULKAN
    return ProbeVulkan(card, rays, why);
#else
    card->clear();
    *why = "this build of the render helper has no Vulkan renderer";
    return false;
#endif
}

Player::~Player() {
    scene_.Report();
    if (!opt_.sceneList.empty() && scene_.any() && !scene_.WriteWorldList(opt_.sceneList.c_str())) LOGE("the list of the world's fixed things could not be written to %ls", opt_.sceneList.c_str());
    delete be_;
    if (ownWindow_) DestroyWindow(ownWindow_);
}

// A replay's own window: the size the game's window had, never shown unless asked for.
HWND Player::MakeWindow(int width, int height) {
    static bool registered = false;
    if (!registered) {
        WNDCLASSW wc = {};
        wc.lpfnWndProc = DefWindowProcW;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, (LPCWSTR)IDC_ARROW);
        wc.lpszClassName = L"HardwarResetReplay";
        RegisterClassW(&wc);
        registered = true;
    }
    HWND w = CreateWindowExW(WS_EX_NOACTIVATE, L"HardwarResetReplay", L"Hardwar Reset: replay", WS_POPUP, 0, 0, std::max(width, 16), std::max(height, 16),
                             nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (w && opt_.show) ShowWindow(w, SW_SHOWNOACTIVATE);
    return w;
}

namespace {

// A replay can be given other picture settings than the recorded ones (--opt name=value, names
// as in the settings file).
void ApplyOverrides(Settings& s, const std::vector<std::pair<std::wstring, std::wstring>>& overrides) {
    for (const auto& o : overrides) {
        const wchar_t* k = o.first.c_str();
        wchar_t* rest = nullptr;
        double v = wcstod(o.second.c_str(), &rest);
        if (o.second.empty() || *rest) {
            LOGE("--opt %ls: '%ls' is not a number; the setting is left as recorded", k, o.second.c_str());
            continue;
        }
        if (!_wcsicmp(k, L"msaa")) s.msaa = (int)v;
        else if (!_wcsicmp(k, L"anisotropy")) s.anisotropy = (int)v;
        else if (!_wcsicmp(k, L"mipmaps")) s.mipmaps = v != 0;
        else if (!_wcsicmp(k, L"vsync")) s.vsync = v != 0;
        else if (!_wcsicmp(k, L"sharp_scaling")) s.sharpScaling = v != 0;
        else if (!_wcsicmp(k, L"native_resolution")) s.nativeScale = v != 0;
        else if (!_wcsicmp(k, L"hud_sharpness")) s.overlaySharpness = (float)v;
        else if (!_wcsicmp(k, L"supersampling")) s.supersample = (float)v;
        else if (!_wcsicmp(k, L"smooth_textures")) s.smoothTextures = v != 0;
        else if (!_wcsicmp(k, L"deband")) s.deband = v != 0;
        else if (!_wcsicmp(k, L"sharpen")) s.sharpen = (float)v;
        else if (!_wcsicmp(k, L"brightness")) s.brightness = (float)v;
        else if (!_wcsicmp(k, L"contrast")) s.contrast = (float)v;
        else if (!_wcsicmp(k, L"saturation")) s.saturation = (float)v;
        else if (!_wcsicmp(k, L"glow")) s.bloom = (float)v;
        else if (!_wcsicmp(k, L"ambient_occlusion")) s.ambientOcclusion = (float)v;
        else if (!_wcsicmp(k, L"picture_view")) s.pictureView = (int)v;
        else if (!_wcsicmp(k, L"lighting")) s.lighting = (int)v;
        else if (!_wcsicmp(k, L"lighting_view")) s.lightingView = (int)v;
        else if (!_wcsicmp(k, L"lighting_rays")) s.lightingRays = (int)v;
        else if (!_wcsicmp(k, L"shadow_rays")) s.shadowRays = (int)v;
        else if (!_wcsicmp(k, L"sky_rays")) s.skyRays = (int)v;
        else if (!_wcsicmp(k, L"exposure")) s.exposure = (float)v;
        else if (!_wcsicmp(k, L"lighting_quality")) {
            // (the level decides the rays again, whatever the recording said; --opt after this one still count)
            s.lightingQuality = (int)v;
            s.lightingRays = 0;
            s.shadowRays = s.skyRays = s.bounceRays = s.mirrorRays = s.bounceDivide = s.smoothPasses = -1;
        } else if (!_wcsicmp(k, L"bounce_rays")) s.bounceRays = (int)v;
        else if (!_wcsicmp(k, L"mirror_rays")) s.mirrorRays = (int)v;
        else if (!_wcsicmp(k, L"bounce_divide")) s.bounceDivide = (int)v;
        else if (!_wcsicmp(k, L"smooth_passes")) s.smoothPasses = (int)v;
        else if (!_wcsicmp(k, L"clouds")) s.clouds = (int)v;
        else if (!_wcsicmp(k, L"haze")) s.haze = (int)v;
        else if (!_wcsicmp(k, L"cloud_steps")) s.cloudSteps = (int)v;
        else if (!_wcsicmp(k, L"haze_steps")) s.hazeSteps = (int)v;
        else if (!_wcsicmp(k, L"view_pitch")) s.viewPitch = (float)v;
        else LOGE("--opt: no picture setting is called '%ls'", k);
    }
}

}  // namespace

Player::Result Player::Execute(const CmdHeader* h, Reply* reply) {
    const uint8_t* p = Payload(h);
    const uint32_t bytes = PayloadBytes(h);
    auto fits = [&](size_t need) { return need <= bytes; };
    memset(reply, 0, sizeof(*reply));

    const Op op = (Op)h->op;
    if (op == Op::Quit) return Result::Quit;

    if (op == Op::Init) {
        // A recording made before the lighting settings existed holds a shorter block of settings:
        // what it lacks keeps its default (the game's own lighting).
        const size_t head = offsetof(InitCmd, settings);
        if (!fits(head + kSettingsBytesBeforeLighting)) return Result::Bad;
        InitCmd c = {};
        c.settings = Settings();
        memcpy(&c, p, head);
        if (initTried_) return Result::Continue;   // one renderer per run
        initTried_ = true;
        const bool older = c.settingsBytes == kSettingsBytesBeforeLighting || c.settingsBytes == kSettingsBytesBeforeQuality || c.settingsBytes == kSettingsBytesBeforeAir;   // (what such a recording lacks keeps its default)
        if ((c.settingsBytes != sizeof(Settings) && !(opt_.replay && older)) || !fits(head + c.settingsBytes)) {
            LOGE("the game's runtime and this render helper are from different versions of Hardwar Reset");
            return Result::Continue;
        }
        memcpy(&c.settings, p + head, c.settingsBytes);
        Settings s = c.settings;
        HWND window = (HWND)(UINT_PTR)c.hwnd;
        if (opt_.replay) {
            window = ownWindow_ = opt_.windowW > 0 ? MakeWindow(opt_.windowW, opt_.windowH) : MakeWindow(c.clientW, c.clientH);
            if (!opt_.show) s.vsync = false;
            ApplyOverrides(s, opt_.overrides);
        }
        if (!window || !IsWindow(window)) {
            LOGE("no window to draw into");
            return Result::Continue;
        }
        Backend* be = CreateBackend(opt_.backend);
        if (be && !be->Init(window, s)) {
            delete be;
            be = nullptr;
        }
        be_ = be;
        if (be_) {
            // the ray-traced lighting, where it was asked for: its materials' properties may be added to by a file beside this program
            wchar_t self[MAX_PATH] = L"";
            GetModuleFileNameW(nullptr, self, MAX_PATH);
            std::wstring materials(self);
            const size_t slash = materials.find_last_of(L"\\/");
            materials = (slash == std::wstring::npos ? std::wstring() : materials.substr(0, slash + 1)) + L"hardwar-reset-materials.ini";
            scene_.SetLighting(s, opt_.materials.empty() ? materials : opt_.materials);
            if (opt_.replay) scene_.SetFixedStep(1.0f / 30.0f);
            reply->ok = 1;
            strncpy(reply->name, be_->Name(), sizeof(reply->name) - 1);
            RECT rc = {};
            GetClientRect(window, &rc);
            LOGI("renderer '%s' started for a %ldx%ld window", be_->Name(), rc.right - rc.left, rc.bottom - rc.top);
        }
        return Result::Continue;
    }

    if (!be_) return Result::Continue;   // no renderer: nothing to carry the rest out with (answered with ok = 0)

    switch (op) {
    case Op::SetFrameSize: {
        if (!fits(sizeof(FrameSizeCmd))) return Result::Bad;
        FrameSizeCmd c;
        memcpy(&c, p, sizeof(c));
        reply->ok = be_->SetFrameSize(c.width, c.height) ? 1 : 0;
        if (reply->ok && (c.width != fw_ || c.height != fh_)) {
            fw_ = c.width;
            fh_ = c.height;
            overlay_.assign((size_t)fw_ * fh_, kOverlayUntouched);
        }
        break;
    }
    case Op::CreateTexture: {
        if (!fits(sizeof(TextureCmd))) return Result::Bad;
        TextureCmd c;
        memcpy(&c, p, sizeof(c));
        textures_[c.id] = be_->CreateTexture(c.width, c.height);
        break;
    }
    case Op::UpdateTexture: {
        if (!fits(sizeof(TextureCmd))) return Result::Bad;
        TextureCmd c;
        memcpy(&c, p, sizeof(c));
        if (c.width <= 0 || c.height <= 0 || !fits(sizeof(TextureCmd) + (size_t)c.width * c.height * 4)) return Result::Bad;
        auto it = textures_.find(c.id);
        if (it != textures_.end() && it->second) {
            be_->UpdateTexture(it->second, (const uint32_t*)(p + sizeof(c)), c.width * 4);
            scene_.TextureFilled(it->second, (const uint32_t*)(p + sizeof(c)), c.width, c.height);
        }
        break;
    }
    case Op::DestroyTexture: {
        if (!fits(sizeof(TextureCmd))) return Result::Bad;
        TextureCmd c;
        memcpy(&c, p, sizeof(c));
        auto it = textures_.find(c.id);
        if (it != textures_.end()) {
            if (it->second) be_->DestroyTexture(it->second);
            textures_.erase(it);
        }
        break;
    }
    case Op::Clear: {
        if (!fits(sizeof(ClearCmd))) return Result::Bad;
        ClearCmd c;
        memcpy(&c, p, sizeof(c));
        be_->Clear(c.hasRect ? &c.rect : nullptr, c.color != 0, c.argb, c.depth != 0, c.z);
        break;
    }
    case Op::SetSceneBox: {
        if (!fits(sizeof(SceneBoxCmd))) return Result::Bad;
        SceneBoxCmd c;
        memcpy(&c, p, sizeof(c));
        be_->SetSceneBox(c.has ? &c.box : nullptr);
        break;
    }
    case Op::Draw: {
        if (!fits(sizeof(DrawCmd))) return Result::Bad;
        DrawCmd c;
        memcpy(&c, p, sizeof(c));
        if (c.count < 0 || !fits(sizeof(DrawCmd) + (size_t)c.count * sizeof(Vertex))) return Result::Bad;
        if (c.state.texture) {
            auto it = textures_.find(c.state.texture);
            c.state.texture = it != textures_.end() ? it->second : 0;
        }
        if (c.count > 0 && (!scene_.any() || scene_.GameDraw(be_, c.state, (const Vertex*)(p + sizeof(DrawCmd)), c.count)))
            be_->Draw(c.state, (const Vertex*)(p + sizeof(DrawCmd)), c.count);
        break;
    }
    case Op::Scene: {
        if (!fits(sizeof(scene::SceneCmd))) return Result::Bad;
        scene::SceneCmd c;
        memcpy(&c, p, sizeof(c));
        if (!fits(sizeof(c) + (size_t)c.bytes) || !scene_.Record(c.kind, p + sizeof(c), c.bytes)) return Result::Bad;
        break;
    }
    case Op::Overlay: {
        if (!fits(sizeof(OverlayCmd))) return Result::Bad;
        OverlayCmd c;
        memcpy(&c, p, sizeof(c));
        if (c.count < 0 || !fits(sizeof(OverlayCmd) + (size_t)c.count * sizeof(RECT))) return Result::Bad;
        const RECT* rects = (const RECT*)(p + sizeof(OverlayCmd));
        const uint8_t* in = p + sizeof(OverlayCmd) + (size_t)c.count * sizeof(RECT);
        const uint8_t* end = p + bytes;
        if (overlay_.empty()) break;
        // put each rectangle's pixels where they were in the game's buffer
        for (int i = 0; i < c.count; ++i) {
            const RECT& r = rects[i];
            if (r.left < 0 || r.top < 0 || r.right > fw_ || r.bottom > fh_ || r.right < r.left || r.bottom < r.top) return Result::Bad;
            size_t rowBytes = (size_t)(r.right - r.left) * 4;
            if ((size_t)(end - in) < rowBytes * (size_t)(r.bottom - r.top)) return Result::Bad;
            for (LONG y = r.top; y < r.bottom; ++y) {
                memcpy(&overlay_[(size_t)y * fw_ + r.left], in, rowBytes);
                in += rowBytes;
            }
        }
        if (c.count > 0 && !scene_.HidesOverlay()) be_->Overlay(overlay_.data(), fw_ * 4, rects, c.count, c.hasPlace ? &c.place : nullptr);
        break;
    }
    case Op::OverlayPacked: {
        if (!fits(sizeof(OverlayCmd))) return Result::Bad;
        OverlayCmd c;
        memcpy(&c, p, sizeof(c));
        if (c.count < 0 || !fits(sizeof(OverlayCmd) + (size_t)c.count * sizeof(RECT))) return Result::Bad;
        const RECT* rects = (const RECT*)(p + sizeof(OverlayCmd));
        const uint32_t* in = (const uint32_t*)(p + sizeof(OverlayCmd) + (size_t)c.count * sizeof(RECT));
        const uint32_t* end = in + (bytes - sizeof(OverlayCmd) - (size_t)c.count * sizeof(RECT)) / 4;
        if (overlay_.empty()) break;
        for (int i = 0; i < c.count; ++i) {
            const RECT& r = rects[i];
            if (r.left < 0 || r.top < 0 || r.right > fw_ || r.bottom > fh_ || r.right < r.left || r.bottom < r.top) return Result::Bad;
            const LONG width = r.right - r.left;
            for (LONG y = r.top; y < r.bottom; ++y) {
                uint32_t* row = &overlay_[(size_t)y * fw_ + r.left];
                for (LONG x = 0; x < width;) {
                    if (in >= end) return Result::Bad;
                    const uint32_t token = *in++, n = token >> 2, kind = token & 3;
                    if (n == 0 || n > (uint32_t)(width - x)) return Result::Bad;
                    if (kind == kLiteral) {
                        if ((size_t)(end - in) < n) return Result::Bad;
                        memcpy(row + x, in, (size_t)n * 4);
                        in += n;
                    } else if (kind == kRun) {
                        if (in >= end) return Result::Bad;
                        std::fill(row + x, row + x + n, *in++);
                    } else if (kind != kSkip) {
                        return Result::Bad;
                    }
                    x += (LONG)n;
                }
            }
        }
        if (c.count > 0 && !scene_.HidesOverlay()) be_->Overlay(overlay_.data(), fw_ * 4, rects, c.count, c.hasPlace ? &c.place : nullptr);
        break;
    }
    case Op::Present: {
        if (scene_.any()) scene_.BeforePresent(be_);
        PresentRect r = be_->Present();
        scene_.FrameDone();
        ++presents_;
        reply->ok = 1;
        reply->x = r.x;
        reply->y = r.y;
        reply->w = r.w;
        reply->h = r.h;
        break;
    }
    case Op::ReadFrame: {
        if (opt_.replay) break;   // a capture point of the recording: the replay decides what to do with it
        if (!fits(sizeof(ReadFrameCmd))) return Result::Bad;
        ReadFrameCmd c;
        memcpy(&c, p, sizeof(c));
        HANDLE mapping = (HANDLE)(UINT_PTR)c.mapping;
        std::vector<uint32_t> px;
        int w = 0, ht = 0;
        if (be_->ReadFrame(px, w, ht) && (uint64_t)w * ht * 4 <= c.capacityBytes) {
            if (void* view = MapViewOfFile(mapping, FILE_MAP_WRITE, 0, 0, 0)) {
                memcpy(view, px.data(), (size_t)w * ht * 4);
                UnmapViewOfFile(view);
                reply->ok = 1;
                reply->readW = w;
                reply->readH = ht;
            }
        }
        if (mapping) CloseHandle(mapping);
        break;
    }
    case Op::WindowSize: {
        if (!fits(sizeof(WindowSizeCmd))) return Result::Bad;
        WindowSizeCmd c;
        memcpy(&c, p, sizeof(c));
        if (ownWindow_ && opt_.windowW == 0 && c.width > 0 && c.height > 0) SetWindowPos(ownWindow_, nullptr, 0, 0, c.width, c.height, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        break;
    }
    case Op::Label: {
        size_t n = 0;
        while (n < bytes && p[n]) ++n;
        label_.assign((const char*)p, n);
        break;
    }
    default:
        return Result::Bad;
    }

    reply->frameW = be_->FrameWidth();
    reply->frameH = be_->FrameHeight();
    reply->renderW = be_->RenderWidth();
    reply->renderH = be_->RenderHeight();
    return Result::Continue;
}

}  // namespace hw::render
