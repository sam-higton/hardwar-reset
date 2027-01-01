// The Vulkan renderer: the frame's pictures and the optional picture passes. See vk_renderer.h;
// each function here does what the one of the same name does in gfx/d3d11_backend.cpp, where
// the reasons for every step are written out.
#include "vk_renderer.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "common/log.h"

namespace hw::render {

using namespace hw::gfx;
using namespace hw::vk;

namespace {
VkViewport Viewport(float x, float y, float w, float h) { return VkViewport{x, y + h, w, -h, 0.0f, 1.0f}; }   // see vk_draw.cpp
}  // namespace

// A picture that can be drawn into, read as a texture and copied from.
bool VulkanBackend::MakeTarget(Image& t, int w, int h, VkFormat format) {
    if (MakeImage(t, w, h, format, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT)) return true;
    LOGE("vulkan: cannot create a %dx%d picture (format %d) for the picture options", w, h, (int)format);
    return false;
}

void VulkanBackend::DestroyTargets() {
    DestroyImage(color_);
    DestroyImage(depth_);
    DestroyImage(resolved_);
    DestroyImage(out_);
    DestroyImage(prep_);
    DestroyImage(dist_);
    DestroyImage(aoA_);
    DestroyImage(aoB_);
    for (Image& b : bloom_) DestroyImage(b);
    bloom_.clear();
    RtDestroyTargets();
}

// Creates what a frame of width x height is drawn with. Without the picture options that is one
// picture for 3D and 2D alike. With them, the 3D view has its own: larger than the frame when
// supersampling, and in finer colour steps when debanding; the frame itself is out_.
bool VulkanBackend::CreateTargets(int width, int height) {
    Flush();
    Drain();

    double ss = post_ ? std::clamp((double)set_.supersample, 1.0, 2.0) : 1.0;
    int sw = std::max(width, std::min(16384, (int)std::lround(width * ss))), sh = std::max(height, std::min(16384, (int)std::lround(height * ss)));
    VkFormat sceneFormat = post_ && set_.deband ? VK_FORMAT_A2B10G10R10_UNORM_PACK32 : VK_FORMAT_B8G8R8A8_UNORM;
    bool wantAo = post_ && set_.ambientOcclusion > 0.0f;

    int samples = 1;
    const VkSampleCountFlags offered = limits_.framebufferColorSampleCounts & limits_.framebufferDepthSampleCounts;
    for (int s = std::clamp(set_.msaa, 1, 8); s > 1; s >>= 1) {
        if (offered & (VkSampleCountFlags)s) {   // the flags' values are the counts
            samples = s;
            break;
        }
    }
    if (wantAo && samples > 1 && !(limits_.sampledImageDepthSampleCounts & (VkSampleCountFlags)samples)) {
        LOGI("vulkan: this graphics hardware cannot read an anti-aliased depth buffer; ambient occlusion is off while anti-aliasing is on");
        wantAo = false;
    }

    DestroyTargets();
    if (sceneFormat != sceneFormat_ || samples != samples_) DestroyPipelines(scenePipes_);   // they are made for one format and sample count
    sceneFormat_ = sceneFormat;
    samples_ = samples;
    aoOn_ = bloomOn_ = false;
    // A view too large for the graphics memory: without supersampling it may still fit.
    auto failed = [&](const char* what) {
        LOGE("vulkan: cannot create the %s for a %dx%d view (x%d)", what, sw, sh, samples_);
        DestroyTargets();
        if (sw == width && sh == height) return false;
        LOGI("vulkan: supersampling is off for this run");
        set_.supersample = 1.0f;
        post_ = WantsPost();
        return CreateTargets(width, height);
    };
    if (!MakeImage(color_, sw, sh, sceneFormat_, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | (samples_ == 1 ? VK_IMAGE_USAGE_SAMPLED_BIT : 0), samples_))
        return failed("frame");
    // The depth buffer; readable as a texture when the occlusion pass wants it.
    if (!MakeImage(depth_, sw, sh, VK_FORMAT_D32_SFLOAT, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | (wantAo ? VK_IMAGE_USAGE_SAMPLED_BIT : 0), samples_, 1,
                   VK_IMAGE_ASPECT_DEPTH_BIT))
        return failed("depth buffer");
    if (samples_ > 1 && !MakeImage(resolved_, sw, sh, sceneFormat_, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT))
        return failed("anti-aliased frame's flat copy");

    if (post_) {
        bool ok = MakeTarget(out_, width, height, VK_FORMAT_B8G8R8A8_UNORM);
        if (ok && (sw != width || sh != height || set_.deband)) ok = MakeTarget(prep_, width, height, VK_FORMAT_A2B10G10R10_UNORM_PACK32);
        if (!ok) {
            LOGE("vulkan: the picture options are off: their pictures could not be created");
            post_ = false;
            return CreateTargets(width, height);
        }
        if (wantAo)
            aoOn_ = MakeTarget(dist_, width, height, VK_FORMAT_R32_SFLOAT) && MakeTarget(aoA_, width, height, VK_FORMAT_R8_UNORM) &&
                    MakeTarget(aoB_, width, height, VK_FORMAT_R8_UNORM);
        if (set_.bloom > 0.0f) {
            // halved until the smallest is some 20 to 40 pixels high, so the glow reaches as far at any resolution
            int levels = std::clamp((int)std::floor(std::log2(height / 20.0)), 3, 8);
            bloom_.resize(levels);
            bloomOn_ = true;
            for (int i = 0; i < levels && bloomOn_; ++i) bloomOn_ = MakeTarget(bloom_[i], std::max(1, width >> (i + 1)), std::max(1, height >> (i + 1)), bloomFormat_);
            if (!bloomOn_) {
                for (Image& b : bloom_) DestroyImage(b);
                bloom_.clear();
            }
        }
    }

    rw_ = width;
    rh_ = height;
    sw_ = sw;
    sh_ = sh;
    if (rtOn_ && !RtCreateTargets(sw, sh)) {
        RtDestroy();   // Rays() is null from here on: the picture is the game's own
    }
    const float black[4] = {0, 0, 0, 1};
    const float far_ = 1.0f;
    ClearScene(black, &far_, nullptr);
    if (post_) ClearColor(out_, black, nullptr, 0);
    frameResolved_ = false;
    sceneDirty_ = false;
    cbValid_ = false;
    LOGI("vulkan: frame %dx%d for the game's %dx%d, %d sample%s per pixel", width, height, fw_, fh_, samples_, samples_ == 1 ? "" : "s");
    if (post_)
        LOGI("vulkan: picture options: 3D view drawn at %dx%d%s%s%s%s", sw, sh, set_.deband ? ", debanding" : "", aoOn_ ? ", ambient occlusion" : "",
             bloomOn_ ? ", glow" : "", set_.sharpen > 0.0f ? ", sharpening" : "");
    return true;
}

// The anti-aliased 3D view brought down to one value a pixel.
void VulkanBackend::Resolve() {
    ToLayout(color_, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    ToLayout(resolved_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageResolve region = {};
    region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.extent = {(uint32_t)sw_, (uint32_t)sh_, 1};
    vkCmdResolveImage(cmd_, color_.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, resolved_.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
}

void VulkanBackend::ResolveFrame() {
    if (post_) return;   // FinishScene does its own
    if (samples_ > 1 && !frameResolved_) Resolve();
    frameResolved_ = true;
}

// One pass of the finishing chain: a rectangle over the whole of `to`, drawn with `ps` from up to
// three textures; srcW x srcH is the size of the first.
void VulkanBackend::RunPass(Image& to, int ps, PostCB& cb, int srcW, int srcH, Image* s0, Image* s1, Image* s2, const VkRect2D* scissor, Blend blend) {
    const VkRect2D all = {{0, 0}, {(uint32_t)to.w, (uint32_t)to.h}};
    SizeOf(cb.srcSize, srcW, srcH);
    DrawQuad(to, ps, blend, &cb, sizeof(cb), s0, s1, s2, linearSampler_, Viewport(0.0f, 0.0f, (float)to.w, (float)to.h), scissor ? scissor : &all, 1);
}

// The optional picture passes: see the Direct3D 11 renderer's FinishScene, which this follows
// step by step.
//
//   prep    the view brought to the frame's size (supersampling) and debanded
//   dist    the depth buffer as distance from the viewer         \  ambient
//   ao      occlusion from that, then smoothed across and down   /  occlusion
//   bloom   bright parts picked out, blurred down and back up a chain of smaller pictures
//   final   sharpening, occlusion, glow, brightness / contrast / saturation, dither
void VulkanBackend::FinishScene() {
    if (!post_ || !sceneDirty_) return;
    sceneDirty_ = false;
    Mark("the game's drawing after it");
    struct Done {
        VulkanBackend* self;
        ~Done() { self->Mark("picture options"); }
    } done{this};

    // 3D drawn after the frame's 2D is a small view of its own inside a menu screen: only the
    // rectangle it covers is finished, and what lies around it in the view's own picture is
    // kept out of the passes that look around a pixel.
    const bool late = late_;
    late_ = false;
    long lateL = 0, lateT = 0, lateR = 0, lateB = 0;
    if (late) {
        // Its edges in the frame's pixels. The game counts a pixel's centre as a whole number, the
        // frame as a half: see scene_vs.
        double ox = boxed_ ? box_.x * rw_ : 0.0, oy = boxed_ ? box_.y * rh_ : 0.0;
        double sx = (boxed_ ? box_.w : 1.0) * rw_ / fw_, sy = (boxed_ ? box_.h : 1.0) * rh_ / fh_;
        double l = ox + (lateX0_ + 0.5) * sx, t = oy + (lateY0_ + 0.5) * sy, r = ox + (lateX1_ + 0.5) * sx, b = oy + (lateY1_ + 0.5) * sy;
        if (samples_ > 1 || sw_ != rw_ || sh_ != rh_) {
            // several samples to a frame pixel: only the pixels wholly inside are taken
            lateL = (long)std::ceil(l - 0.001);
            lateT = (long)std::ceil(t - 0.001);
            lateR = (long)std::floor(r + 0.001);
            lateB = (long)std::floor(b + 0.001);
        } else {
            // one sample: the pixels whose centre is inside, which are the ones that were drawn
            lateL = (long)std::ceil(l - 0.501);
            lateT = (long)std::ceil(t - 0.501);
            lateR = (long)std::ceil(r - 0.501);
            lateB = (long)std::ceil(b - 0.501);
        }
        lateL = std::max(lateL, 0L);
        lateT = std::max(lateT, 0L);
        lateR = std::min(lateR, (long)rw_);
        lateB = std::min(lateB, (long)rh_);
        if (lateR <= lateL || lateB <= lateT) return;
    }

    if (samples_ > 1) Resolve();

    // where the 3D view is in the frame: all of it, or the menus' rectangle (SetSceneBox)
    float x0 = boxed_ ? box_.x * rw_ : 0.0f, y0 = boxed_ ? box_.y * rh_ : 0.0f;
    float x1 = boxed_ ? x0 + box_.w * rw_ : (float)rw_, y1 = boxed_ ? y0 + box_.h * rh_ : (float)rh_;
    if (late) {
        x0 = (float)lateL;
        y0 = (float)lateT;
        x1 = (float)lateR;
        y1 = (float)lateB;
    }
    const long viewL = (long)std::floor(x0), viewT = (long)std::floor(y0), viewR = (long)std::ceil(x1), viewB = (long)std::ceil(y1);
    const VkRect2D view = RectIn(viewL, viewT, viewR, viewB, rw_, rh_);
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

    Image* scene = samples_ > 1 ? &resolved_ : &color_;
    Image* shown = scene;   // the view at the frame's size
    if (prep_.image) {
        RunPass(prep_, kPsPrep, cb, sw_, sh_, scene);
        shown = &prep_;
    }

    // Ambient occlusion: distance from the depth buffer, by the line through this frame's
    // vertices' (distance, depth squared).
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
        // The ray-traced picture has this from its rays into the sky, and better: what is hidden
        // from the sky is darker there already.
        if (rtTracedFrame_) ao = false;
    }
    rtTracedFrame_ = false;
    if (ao) {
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
            ClearColor(dist_, sky, nullptr, 0);
        }
        RunPass(dist_, samples_ > 1 ? kPsLinMs : kPsLin, cb, sw_, sh_, &depth_, nullptr, nullptr, late ? &view : nullptr);
        RunPass(aoA_, kPsAo, cb, rw_, rh_, &dist_);
        cb.blurDir[0] = 1.0f;
        cb.blurDir[1] = 0.0f;
        RunPass(aoB_, kPsAoBlur, cb, rw_, rh_, &aoA_, &dist_);
        cb.blurDir[0] = 0.0f;
        cb.blurDir[1] = 1.0f;
        RunPass(aoA_, kPsAoBlur, cb, rw_, rh_, &aoB_, &dist_);
    }

    if (bloomOn_) {
        int levels = (int)bloom_.size();
        // What glows is what is clearly brighter than the sky, and the sky has the colour of the game's haze.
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
            ClearColor(bloom_[0], black, nullptr, 0);
            Image& b = bloom_[0];
            long pl = (viewL * b.w + rw_ - 1) / rw_ + 1, pt = (viewT * b.h + rh_ - 1) / rh_ + 1, pr = viewR * b.w / rw_ - 1, pb = viewB * b.h / rh_ - 1;
            if (pr > pl && pb > pt) {
                const VkRect2D part = RectIn(pl, pt, pr, pb, b.w, b.h);
                RunPass(b, kPsBloom, cb, rw_, rh_, shown, nullptr, nullptr, &part);
            }
        } else {
            RunPass(bloom_[0], kPsBloom, cb, rw_, rh_, shown);
        }
        cb.bloomParams[3] = 1.0f;
        for (int i = 1; i < levels; ++i) RunPass(bloom_[i], kPsBloom, cb, bloom_[i - 1].w, bloom_[i - 1].h, &bloom_[i - 1]);
        cb.bloomParams[3] = 2.0f;
        cb.blurDir[2] = kBloomSpread;
        for (int i = levels - 2; i >= 0; --i) RunPass(bloom_[i], kPsBloom, cb, bloom_[i + 1].w, bloom_[i + 1].h, &bloom_[i + 1], nullptr, nullptr, nullptr, Blend::Add);
    }
    if (!ao) cb.aoParams[0] = 0.0f;

    // the view's part of the frame only: beside the menus' rectangle the frame stays black
    if (boxed_ && !late) {
        const float black[4] = {0, 0, 0, 1};
        ClearColor(out_, black, nullptr, 0);
    }
    RunPass(out_, kPsFinal, cb, rw_, rh_, shown, ao ? &aoA_ : nullptr, bloomOn_ ? &bloom_[0] : nullptr, &view);
}

}  // namespace hw::render
