// The Vulkan renderer: textures, clearing, the game's 3D and its 2D layer. See vk_renderer.h;
// each function here does what the one of the same name does in gfx/d3d11_backend.cpp.
#include "vk_renderer.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "common/log.h"

namespace hw::render {

using namespace hw::gfx;
using namespace hw::vk;

namespace {

const VkDeviceSize kConstantsBytes = 256;   // as in vk_renderer.cpp

VkSamplerAddressMode MapAddress(uint8_t a) {   // D3DTADDRESS_*
    switch (a) {
        case 2: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
        case 3: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        case 4: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
        default: return VK_SAMPLER_ADDRESS_MODE_REPEAT;
    }
}

// Direct3D's clip space has y pointing up, Vulkan's down. A viewport of negative height turns
// it over, so the shaders can be the same for both.
VkViewport Viewport(float x, float y, float w, float h) { return VkViewport{x, y + h, w, -h, 0.0f, 1.0f}; }

}  // namespace

bool VulkanBackend::SetFrameSize(int width, int height) {
    if (width <= 0 || height <= 0) return false;
    if (width == fw_ && height == fh_ && color_.image) return true;
    Flush();
    Drain();

    // the overlay keeps the game's resolution
    DestroyImage(overlay_);
    if (!MakeImage(overlay_, width, height, VK_FORMAT_B8G8R8A8_UNORM, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)) {
        LOGE("vulkan: cannot create the %dx%d overlay", width, height);
        return false;
    }
    const float untouched[4] = {0, 0, 0, 1};   // kOverlayUntouched
    ClearColor(overlay_, untouched, nullptr, 0);

    fw_ = width;
    fh_ = height;
    int w, h;
    WantedRenderSize(w, h);
    return CreateTargets(w, h);
}

// The size the frame should be kept at: the size it is shown at when that is larger than the
// game's resolution (so 3D is drawn with every pixel the window has), else the game's.
void VulkanBackend::WantedRenderSize(int& w, int& h) const {
    w = fw_;
    h = fh_;
    if (!set_.nativeScale || swapW_ <= 0 || swapH_ <= 0) return;
    double scale = std::min((double)swapW_ / fw_, (double)swapH_ / fh_);
    if (scale <= 1.0) return;
    w = std::clamp((int)std::lround(fw_ * scale), fw_, std::min(swapW_, 16384));
    h = std::clamp((int)std::lround(fh_ * scale), fh_, std::min(swapH_, 16384));
}

bool VulkanBackend::WantsPost() const {
    return set_.supersample > 1.01f || set_.deband || set_.sharpen > 0.0f || set_.bloom > 0.0f || set_.ambientOcclusion > 0.0f ||
           std::fabs(set_.brightness - 1.0f) > 0.001f || std::fabs(set_.contrast - 1.0f) > 0.001f || std::fabs(set_.saturation - 1.0f) > 0.001f;
}

// ---- textures ------------------------------------------------------------------------------

TextureId VulkanBackend::CreateTexture(int width, int height) {
    if (width <= 0 || height <= 0) return 0;
    Tex t;
    t.mips = set_.mipmaps;   // whether the game's own drawing uses them
    const bool smaller = t.mips || rtOn_;   // the ray-traced picture always does
    int levels = 1;
    if (smaller)
        for (int m = std::max(width, height); m > 1; m >>= 1) ++levels;   // down to one pixel
    if (!MakeImage(t.img, width, height, VK_FORMAT_B8G8R8A8_UNORM,
                   VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | (smaller ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT : 0), 1, levels)) {
        LOGE("vulkan: cannot create a %dx%d texture", width, height);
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

void VulkanBackend::UpdateTexture(TextureId id, const uint32_t* bgra, int pitchBytes) {
    if (id == 0 || id > textures_.size() || !textures_[id - 1].used) return;
    Flush();   // primitives already queued must still see the old contents
    Tex& t = textures_[id - 1];
    Image& img = t.img;
    Slice up = Alloc((VkDeviceSize)img.w * img.h * 4, 4);
    if (!up.data) return;
    for (int y = 0; y < img.h; ++y) memcpy(up.data + (size_t)y * img.w * 4, (const uint8_t*)bgra + (size_t)y * pitchBytes, (size_t)img.w * 4);

    ToLayout(img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkBufferImageCopy region = {};
    region.bufferOffset = up.offset;
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {(uint32_t)img.w, (uint32_t)img.h, 1};
    vkCmdCopyBufferToImage(cmd_, up.buffer, img.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

    if (img.mips > 1) {
        // each smaller level is the one above it halved, every pixel the average of four
        int w = img.w, h = img.h;
        for (int level = 1; level < img.mips; ++level) {
            LayoutBarrier(img.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_TRANSFER_BIT,
                          VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT, (uint32_t)(level - 1), 1);
            int nw = std::max(1, w / 2), nh = std::max(1, h / 2);
            VkImageBlit blit = {};
            blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, (uint32_t)(level - 1), 0, 1};
            blit.srcOffsets[1] = {w, h, 1};
            blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, (uint32_t)level, 0, 1};
            blit.dstOffsets[1] = {nw, nh, 1};
            vkCmdBlitImage(cmd_, img.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, img.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);
            w = nw;
            h = nh;
        }
        // every level but the last was read from; all of them become textures
        LayoutBarrier(img.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_TRANSFER_BIT,
                      VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT, 0, (uint32_t)(img.mips - 1));
        LayoutBarrier(img.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_TRANSFER_BIT,
                      VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT, (uint32_t)(img.mips - 1), 1);
        img.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    } else {
        ToLayout(img, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    }
    t.filled = true;
}

// A texture drawn with before the game filled it: all zero, as Direct3D hands a new one out.
void VulkanBackend::FillEmpty(Tex& t) {
    ToLayout(t.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    const VkClearColorValue zero = {};
    const VkImageSubresourceRange all = {VK_IMAGE_ASPECT_COLOR_BIT, 0, (uint32_t)t.img.mips, 0, 1};
    vkCmdClearColorImage(cmd_, t.img.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &zero, 1, &all);
    ToLayout(t.img, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    t.filled = true;
}

void VulkanBackend::DestroyTexture(TextureId id) {
    if (id == 0 || id > textures_.size() || !textures_[id - 1].used) return;
    Flush();
    // commands already recorded, and the frame the graphics card is still on, may draw with it:
    // it goes when this command list is next started over
    frames_[cur_].garbage.push_back(textures_[id - 1].img);
    textures_[id - 1] = Tex();
    haveApplied_ = false;
}

// ---- clearing --------------------------------------------------------------------------------

// A rectangle with its edges rounded outwards, kept inside a picture of w x h.
VkRect2D VulkanBackend::RectIn(double l, double t, double r, double b, int w, int h) const {
    long x0 = std::clamp((long)std::floor(l), 0L, (long)w), y0 = std::clamp((long)std::floor(t), 0L, (long)h);
    long x1 = std::clamp((long)std::ceil(r), x0, (long)w), y1 = std::clamp((long)std::ceil(b), y0, (long)h);
    return VkRect2D{{(int32_t)x0, (int32_t)y0}, {(uint32_t)(x1 - x0), (uint32_t)(y1 - y0)}};
}

// A rectangle given in the game's pixels, in a picture of tw x th that holds the frame (the
// picture may be larger than the game's resolution, and the game's frame may sit in a part of it).
VkRect2D VulkanBackend::GameRectIn(const RECT& r, int tw, int th) const {
    double ox = boxed_ ? box_.x * tw : 0.0, oy = boxed_ ? box_.y * th : 0.0;
    double sx = (boxed_ ? box_.w : 1.0) * tw / fw_, sy = (boxed_ ? box_.h : 1.0) * th / fh_;
    return RectIn(ox + r.left * sx, oy + r.top * sy, ox + r.right * sx, oy + r.bottom * sy, tw, th);
}

// Clears the 3D view's colour and / or depth, in all of it or one rectangle.
void VulkanBackend::ClearScene(const float* color, const float* z, const VkRect2D* rect) {
    VkClearRect area = {};
    area.rect = rect ? *rect : VkRect2D{{0, 0}, {(uint32_t)sw_, (uint32_t)sh_}};
    area.layerCount = 1;
    if (area.rect.extent.width == 0 || area.rect.extent.height == 0) return;
    UseScenePass();
    VkClearAttachment what[2] = {};
    uint32_t n = 0;
    if (color) {
        what[n].aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        memcpy(what[n].clearValue.color.float32, color, sizeof(float) * 4);
        ++n;
    }
    if (z) {
        what[n].aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
        what[n].clearValue.depthStencil.depth = *z;
        ++n;
    }
    if (n) vkCmdClearAttachments(cmd_, n, what, 1, &area);
}

// Clears rectangles of a picture (all of it with count 0) to one colour.
void VulkanBackend::ClearColor(Image& img, const float color[4], const VkRect2D* rects, uint32_t count) {
    if (!img.image) return;
    VkClearRect areas[8];
    VkClearAttachment what = {};
    what.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    memcpy(what.clearValue.color.float32, color, sizeof(float) * 4);
    const VkRect2D whole = {{0, 0}, {(uint32_t)img.w, (uint32_t)img.h}};
    if (count == 0) {
        rects = &whole;
        count = 1;
    }
    if (&img == &color_) UseScenePass();   // stays in the pass the 3D is drawn in
    else BeginPass(&img, nullptr);
    uint32_t n = 0;
    for (uint32_t i = 0; i <= count; ++i) {
        if (i < count && rects[i].extent.width > 0 && rects[i].extent.height > 0) {
            areas[n].rect = rects[i];
            areas[n].baseArrayLayer = 0;
            areas[n].layerCount = 1;
            ++n;
        }
        if (n == std::size(areas) || (i == count && n)) {
            vkCmdClearAttachments(cmd_, 1, &what, n, areas);
            n = 0;
        }
    }
}

// With the picture options on, a colour clear goes to the 3D view and to the frame as shown:
// the game clears the frame when it is about to draw 2D only, and that must not wait for 3D.
void VulkanBackend::Clear(const RECT* rect, bool color, uint32_t argb, bool depth, float z) {
    if (!color_.image) return;
    Flush();
    frameResolved_ = false;
    RECT full = {0, 0, fw_, fh_};
    bool whole = !rect || (rect->left <= 0 && rect->top <= 0 && rect->right >= fw_ && rect->bottom >= fh_);
    float c[4];
    ColorToFloat(argb, c);
    c[3] = 1.0f;
    if (whole && !boxed_) {
        ClearScene(color ? c : nullptr, depth ? &z : nullptr, nullptr);
        if (color && post_) ClearColor(out_, c, nullptr, 0);
        return;
    }
    RECT r = full;
    if (!whole && !IntersectRect(&r, rect, &full)) return;
    VkRect2D dr = GameRectIn(r, sw_, sh_);
    ClearScene(color ? c : nullptr, depth ? &z : nullptr, &dr);
    if (color && post_) {
        VkRect2D fr = GameRectIn(r, rw_, rh_);
        ClearColor(out_, c, &fr, 1);
    }
}

VkViewport VulkanBackend::SceneViewport() const {
    // vertices stay in the game's pixels (see scene_vs); the viewport stretches them over the frame or the box
    if (!boxed_) return Viewport(0.0f, 0.0f, (float)sw_, (float)sh_);
    return Viewport(box_.x * sw_, box_.y * sh_, box_.w * sw_, box_.h * sh_);
}

void VulkanBackend::SetSceneBox(const FrameRectF* box) {
    if (!color_.image) return;
    bool on = box != nullptr;
    bool same = on == boxed_ && (!on || memcmp(box, &box_, sizeof(box_)) == 0);
    if (!same) {
        Flush();
        boxed_ = on;
        if (on) box_ = *box;
        viewportSet_ = false;
    }
    if (!on) return;
    // black beside the rectangle (every frame: the game only clears its own frame)
    Flush();
    frameResolved_ = false;
    auto blackBeside = [&](Image& target, long w, long h) {
        long x0 = (long)std::floor(box_.x * w), y0 = (long)std::floor(box_.y * h);
        long x1 = (long)std::ceil((box_.x + box_.w) * w), y1 = (long)std::ceil((box_.y + box_.h) * h);
        VkRect2D bars[4];
        uint32_t n = 0;
        if (x0 > 0) bars[n++] = RectIn(0, 0, x0, h, (int)w, (int)h);
        if (x1 < w) bars[n++] = RectIn(x1, 0, w, h, (int)w, (int)h);
        if (y0 > 0) bars[n++] = RectIn(x0, 0, x1, y0, (int)w, (int)h);
        if (y1 < h) bars[n++] = RectIn(x0, y1, x1, h, (int)w, (int)h);
        const float black[4] = {0, 0, 0, 1};
        if (n) ClearColor(target, black, bars, n);
    };
    blackBeside(color_, sw_, sh_);
    if (post_ && out_.image) blackBeside(out_, rw_, rh_);   // the frame as shown keeps its own picture of it
}

// ---- the game's 3D ---------------------------------------------------------------------------

void VulkanBackend::Draw(const DrawState& state, const Vertex* vertices, int count) {
    if (count <= 0 || !color_.image) return;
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

VkSampler VulkanBackend::SamplerFor(const DrawState& s, bool hasMips) {
    bool minLinear = s.minFilter >= 2, magLinear = s.magFilter >= 2;
    int mip = hasMips ? (s.mipFilter >= 3 ? 2 : s.mipFilter == 2 ? 1 : (set_.mipmaps ? 2 : 0)) : 0;   // 0 none, 1 nearest, 2 linear
    bool aniso = anisotropic_ && set_.anisotropy > 1 && minLinear && magLinear;
    uint32_t key = (minLinear ? 1u : 0) | (magLinear ? 2u : 0) | (uint32_t)mip << 2 | (aniso ? 16u : 0) | (uint32_t)s.addressU << 8 | (uint32_t)s.addressV << 12;
    auto it = samplers_.find(key);
    if (it != samplers_.end()) return it->second;
    VkSamplerCreateInfo d = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    d.minFilter = minLinear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    d.magFilter = magLinear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    d.mipmapMode = aniso || mip == 2 ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    d.maxAnisotropy = 1.0f;
    if (aniso) {
        d.anisotropyEnable = VK_TRUE;
        d.maxAnisotropy = std::min((float)std::clamp(set_.anisotropy, 2, 16), limits_.maxSamplerAnisotropy);
    }
    d.addressModeU = MapAddress(s.addressU);
    d.addressModeV = MapAddress(s.addressV);
    d.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    d.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
    d.minLod = 0.0f;
    // Without mip levels in use only the largest is read. (Vulkan chooses between the enlarging
    // and the reducing filter by the level it would have taken; a limit of a quarter level keeps
    // that choice alive where the two differ.)
    d.maxLod = mip == 0 ? (minLinear != magLinear ? 0.25f : 0.0f) : VK_LOD_CLAMP_NONE;
    VkSampler st = VK_NULL_HANDLE;
    if (!Ok(vkCreateSampler(dev_, &d, nullptr, &st), "creating a sampler")) st = linearSampler_;
    else samplers_[key] = st;
    return st;
}

void VulkanBackend::UseScenePass() {
    BeginPass(&color_, &depth_);
    if (viewportSet_) return;
    viewportSet_ = true;
    haveApplied_ = false;
    VkViewport vp = SceneViewport();
    vkCmdSetViewport(cmd_, 0, 1, &vp);
    const VkRect2D all = {{0, 0}, {(uint32_t)sw_, (uint32_t)sh_}};
    vkCmdSetScissor(cmd_, 0, 1, &all);
}

void VulkanBackend::ApplyState(const DrawState& s, const Tex* tex) {
    if (!haveApplied_ || memcmp(&s, &applied_, sizeof(DrawState)) != 0) {
        VkPipeline p = ScenePipeline(s);
        if (p != boundPipeline_) {
            vkCmdBindPipeline(cmd_, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
            boundPipeline_ = p;
        }
        // Winding is judged in screen space, as Direct3D 6 does: D3DCULL_CCW (3) drops counter-clockwise triangles.
        vkCmdSetCullMode(cmd_, s.cullMode == 3 ? VK_CULL_MODE_BACK_BIT : s.cullMode == 2 ? VK_CULL_MODE_FRONT_BIT : VK_CULL_MODE_NONE);
        vkCmdSetDepthTestEnable(cmd_, s.zEnable ? VK_TRUE : VK_FALSE);
        vkCmdSetDepthWriteEnable(cmd_, s.zEnable && s.zWrite ? VK_TRUE : VK_FALSE);
        vkCmdSetDepthCompareOp(cmd_, s.zFunc >= 1 && s.zFunc <= 8 ? (VkCompareOp)(s.zFunc - 1) : VK_COMPARE_OP_LESS_OR_EQUAL);   // D3DCMP_* is Vulkan's numbering plus one
        applied_ = s;
        haveApplied_ = true;
        boundSet_ = VK_NULL_HANDLE;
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
    if (smooth) SizeOf(cb.texSize, tex->img.w, tex->img.h);
    cb.flags = (tex ? FLAG_TEXTURE : 0) | (s.fogEnable ? FLAG_FOG : 0) | (s.specularEnable ? FLAG_SPECULAR : 0) | (s.flatShade ? FLAG_FLAT : 0) |
               (s.alphaTestEnable ? FLAG_ALPHATEST : 0) | (s.colorKeyEnable && tex ? FLAG_COLORKEY : 0) | (smooth ? FLAG_SMOOTHMAG : 0);
    if (!cbValid_ || memcmp(&cb, &cbShadow_, sizeof(cb)) != 0) {
        Slice c = Alloc(kConstantsBytes, kConstantsBytes);
        if (c.data) {
            memcpy(c.data, &cb, sizeof(cb));
            drawSlice_ = c;
            cbShadow_ = cb;
            cbValid_ = true;
        }
    }
    if (!drawSlice_.buffer) return;

    // which texture, sampler and block of constants: one set for each combination a frame uses
    VkImageView view = tex ? tex->img.view : dummy_.view;
    VkSampler sampler = SamplerFor(s, tex && tex->mips);
    FrameCtx& f = frames_[cur_];
    const SetKey key = {(uint64_t)view, (uint64_t)sampler, (uint64_t)drawSlice_.buffer};
    VkDescriptorSet set = VK_NULL_HANDLE;
    auto it = f.sceneSets.find(key);
    if (it != f.sceneSets.end()) {
        set = it->second;
    } else {
        set = AllocSet();
        if (!set) return;
        const VkImageView views[3] = {view, VK_NULL_HANDLE, VK_NULL_HANDLE};
        const VkImageLayout layouts[3] = {VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        WriteSet(set, drawSlice_.buffer, drawSlice_.buffer, views, layouts, sampler);
        f.sceneSets[key] = set;
    }
    if (set != boundSet_ || drawSlice_.offset != boundOffset_) {
        const uint32_t offsets[2] = {(uint32_t)drawSlice_.offset, (uint32_t)drawSlice_.offset};
        vkCmdBindDescriptorSets(cmd_, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &set, 2, offsets);
        boundSet_ = set;
        boundOffset_ = drawSlice_.offset;
    }
}

void VulkanBackend::Flush() {
    if (batch_.empty()) return;
    int count = (int)batch_.size();

    Tex* tex = nullptr;
    if (batchState_.texture != 0) {
        if (batchState_.texture <= textures_.size() && textures_[batchState_.texture - 1].used) tex = &textures_[batchState_.texture - 1];
        else if (unknownTextureWarnings_++ < 4) LOGI("vulkan: draw with unknown texture id %u", (unsigned)batchState_.texture);
    }
    if (tex && !tex->filled) FillEmpty(*tex);   // before the pass: it cannot be done inside one

    UseScenePass();
    ApplyState(batchState_, tex);
    Slice v = Alloc((VkDeviceSize)count * sizeof(Vertex), sizeof(Vertex));
    if (v.data && boundSet_ && boundPipeline_) {
        memcpy(v.data, batch_.data(), (size_t)count * sizeof(Vertex));
        vkCmdBindVertexBuffers(cmd_, 0, 1, &v.buffer, &v.offset);
        vkCmdDraw(cmd_, (uint32_t)count, 1, 0, 0);
    }
    if (post_) {
        if (hudThisFrame_) {
            // 3D after the frame's 2D: a picture inside a menu screen. FinishScene does its rectangle only.
            if (!late_) {
                late_ = true;
                lateX0_ = lateY0_ = 1.0e9f;
                lateX1_ = lateY1_ = -1.0e9f;
            }
            for (const Vertex& vx : batch_) {
                lateX0_ = std::min(lateX0_, vx.x);
                lateY0_ = std::min(lateY0_, vx.y);
                lateX1_ = std::max(lateX1_, vx.x);
                lateY1_ = std::max(lateY1_, vx.y);
            }
            if (!warnedLate3d_) {
                warnedLate3d_ = true;
                LOGI("vulkan: the game drew 3D after its 2D in one frame (a picture inside a menu screen); it is finished on its own rectangle");
            }
        }
        sceneDirty_ = true;
        if (batchState_.fogEnable) hazeColor_ = batchState_.fogColor;
        if (aoOn_ && batchState_.zEnable && batchState_.zWrite) {
            // for FinishScene: how this frame's depth values go with distance
            for (const Vertex& vx : batch_) {
                if (!(vx.rhw > 0.0f) || !(vx.z > 0.0f) || !(vx.z < 1.0f)) continue;
                double w = 1.0 / vx.rhw, y = (double)vx.z * vx.z;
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

// ---- rectangles: the 2D layer, the picture passes, showing the frame --------------------------

// Draws one rectangle over `to` with quad_vs and the pixel shader `ps`, reading up to three
// pictures, once for each scissor rectangle. What the pictures are set up for is changed first,
// since that cannot be done once the pass has begun.
void VulkanBackend::DrawQuad(Image& to, int ps, Blend blend, const void* constants, size_t constantsBytes, Image* s0, Image* s1, Image* s2, VkSampler sampler,
                             const VkViewport& viewport, const VkRect2D* scissors, int scissorCount) {
    Image* sources[3] = {s0, s1, s2};
    VkImageView views[3] = {};
    VkImageLayout layouts[3] = {};
    for (int i = 0; i < 3; ++i) {
        if (!sources[i]) continue;
        layouts[i] = sources[i]->aspect == VK_IMAGE_ASPECT_DEPTH_BIT ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        views[i] = sources[i]->view;
        ToLayout(*sources[i], layouts[i]);
    }
    BeginPass(&to, nullptr);
    VkPipeline p = QuadPipeline(ps, to.format, blend, to.samples);
    if (!p) return;
    if (p != boundPipeline_) {
        vkCmdBindPipeline(cmd_, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
        boundPipeline_ = p;
    }
    haveApplied_ = false;   // the 3D pipelines' own state has to be set again after this one
    viewportSet_ = false;

    if (!quadSlice_.buffer) {
        quadSlice_ = Alloc(kConstantsBytes, kConstantsBytes);
        if (!quadSlice_.data) return;
        const QuadCB q = {{-1.0f, 1.0f, 1.0f, -1.0f}, {0.0f, 0.0f, 1.0f, 1.0f}};
        memcpy(quadSlice_.data, &q, sizeof(q));
    }
    Slice c = quadSlice_;   // a shader without constants of its own still has to be given a block
    if (constants) {
        c = Alloc(kConstantsBytes, kConstantsBytes);
        if (!c.data) return;
        memcpy(c.data, constants, constantsBytes);
    }
    VkDescriptorSet set = AllocSet();
    if (!set) return;
    WriteSet(set, quadSlice_.buffer, c.buffer, views, layouts, sampler);
    const uint32_t offsets[2] = {(uint32_t)quadSlice_.offset, (uint32_t)c.offset};
    vkCmdBindDescriptorSets(cmd_, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &set, 2, offsets);
    boundSet_ = VK_NULL_HANDLE;

    vkCmdSetViewport(cmd_, 0, 1, &viewport);
    for (int i = 0; i < scissorCount; ++i) {
        if (scissors[i].extent.width == 0 || scissors[i].extent.height == 0) continue;
        vkCmdSetScissor(cmd_, 0, 1, &scissors[i]);
        vkCmdDraw(cmd_, 4, 1, 0, 0);
    }
}

void VulkanBackend::Overlay(const uint32_t* pixels, int pitchBytes, const RECT* rects, int count, const FrameRectF* place) {
    if (!color_.image || count <= 0) return;
    Flush();
    FinishScene();   // the 3D view is complete: from here on the game draws over it
    hudThisFrame_ = true;
    frameResolved_ = false;

    // the rectangles' pixels, one after the other, into the overlay picture
    rects_.clear();
    VkDeviceSize total = 0;
    for (int i = 0; i < count; ++i) {
        VkRect2D r = RectIn(rects[i].left, rects[i].top, rects[i].right, rects[i].bottom, fw_, fh_);
        if (r.extent.width == 0 || r.extent.height == 0) continue;
        rects_.push_back(r);
        total += (VkDeviceSize)r.extent.width * r.extent.height * 4;
    }
    if (rects_.empty()) return;
    Slice up = Alloc(total, 4);
    if (!up.data) return;
    regions_.clear();
    VkDeviceSize at = 0;
    for (const VkRect2D& r : rects_) {
        const size_t rowBytes = (size_t)r.extent.width * 4;
        for (uint32_t y = 0; y < r.extent.height; ++y)
            memcpy(up.data + at + y * rowBytes, (const uint8_t*)pixels + (size_t)(r.offset.y + y) * pitchBytes + (size_t)r.offset.x * 4, rowBytes);
        VkBufferImageCopy region = {};
        region.bufferOffset = up.offset + at;
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageOffset = {r.offset.x, r.offset.y, 0};
        region.imageExtent = {r.extent.width, r.extent.height, 1};
        regions_.push_back(region);
        at += rowBytes * r.extent.height;
    }
    ToLayout(overlay_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    vkCmdCopyBufferToImage(cmd_, up.buffer, overlay_.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, (uint32_t)regions_.size(), regions_.data());

    // where the whole overlay goes, in frame pixels
    float dx0 = 0.0f, dy0 = 0.0f, dx1 = (float)rw_, dy1 = (float)rh_;
    if (place) {
        dx0 = place->x * rw_;
        dy0 = place->y * rh_;
        dx1 = dx0 + place->w * rw_;
        dy1 = dy0 + place->h * rh_;
    }
    bool exact = !place && rw_ == fw_ && rh_ == fh_;   // pixel for pixel: no filtering needed

    Image& target = post_ ? out_ : color_;
    const VkViewport vp = Viewport(0.0f, 0.0f, (float)rw_, (float)rh_);
    if (exact) {
        DrawQuad(target, kPsOverlay, Blend::Opaque, nullptr, 0, &overlay_, nullptr, nullptr, pointSampler_, vp, rects_.data(), (int)rects_.size());
    } else {
        const OverlayCB o = {{dx0, dy0, dx1, dy1}, {(float)fw_, (float)fh_}, std::clamp(set_.overlaySharpness, 0.0f, 1.0f), 0.0f};
        // One pass over the area the rectangles cover (plus the filter's reach), so that no frame
        // pixel is blended twice where rectangles touch. The texture holds the fill value
        // everywhere else, which the shader skips.
        long x0 = rects[0].left, y0 = rects[0].top, x1 = rects[0].right, y1 = rects[0].bottom;
        for (int i = 1; i < count; ++i) {
            x0 = std::min(x0, rects[i].left);
            y0 = std::min(y0, rects[i].top);
            x1 = std::max(x1, rects[i].right);
            y1 = std::max(y1, rects[i].bottom);
        }
        float sx = (dx1 - dx0) / fw_, sy = (dy1 - dy0) / fh_;
        const VkRect2D sr = RectIn(dx0 + (x0 - 1) * sx, dy0 + (y0 - 1) * sy, dx0 + (x1 + 1) * sx, dy0 + (y1 + 1) * sy, rw_, rh_);
        DrawQuad(target, kPsOverlayScaled, Blend::Premultiplied, &o, sizeof(o), &overlay_, nullptr, nullptr, pointSampler_, vp, &sr, 1);
    }

    // Put the fill value back, so the texture only ever holds what the game drew since the last overlay.
    const float untouched[4] = {0, 0, 0, 1};
    ClearColor(overlay_, untouched, rects_.data(), (uint32_t)rects_.size());
}

}  // namespace hw::render
