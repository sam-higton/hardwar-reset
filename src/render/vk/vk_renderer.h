#pragma once
// The Vulkan implementation of the rendering backend (gfx/backend.h). It lives in the render
// helper only, and draws the same picture as the Direct3D 11 one (gfx/d3d11_backend.cpp) from
// the same shader sources: what the two share is in gfx/picture_shared.h, and the passes here
// follow that file function by function, so the two can be read side by side.
//
// Where Vulkan differs in kind from Direct3D 11:
//   - Nothing is drawn at once. Every call is recorded into a list of commands that goes to
//     the graphics card when the frame is shown (or read back). Two such lists take turns, so
//     the next frame can be recorded while the card still works on the last one.
//   - Drawing happens in "passes" onto one picture (and depth buffer) at a time, and a picture
//     has to be switched between being drawn into, read as a texture and copied. ToLayout and
//     BeginPass keep track of that; anything that is not a draw ends the pass.
//   - Vertices, constants and uploads go into one block of memory per list (Alloc), handed out
//     front to back and started over when the list is reused.
//
// The source files: vk_renderer.cpp (start-up, memory, frames, the window, reading back),
// vk_draw.cpp (textures, clearing, 3D, the 2D layer), vk_picture.cpp (the frame's pictures and
// the optional picture passes) and vk_rays.cpp (the ray-traced picture: gfx/ray_scene.h).
#include <array>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

#include "gfx/backend.h"
#include "gfx/picture_shared.h"
#include "gfx/ray_scene.h"
#include "vk_api.h"

namespace hw::render {

gfx::Backend* CreateVulkanBackend();
// Whether Vulkan can be used here at all (false: why not), and if so the card it would draw
// with and whether that card can trace rays (if not, why not). Opens no window and draws nothing.
bool ProbeVulkan(std::string* card, bool* rays, std::string* why);

// Hands out pieces of a stretch of numbers (memory, places in a list) and takes them back.
struct Ranges {
    std::vector<std::pair<uint64_t, uint64_t>> free;   // start and length, in order
    void Reset(uint64_t size) { free.assign(1, std::make_pair((uint64_t)0, size)); }
    bool Take(uint64_t size, uint64_t* at);
    void Give(uint64_t at, uint64_t size);
};

class VulkanBackend final : public gfx::Backend, public gfx::RayScene {
public:
    ~VulkanBackend() override;
    bool Init(HWND window, const gfx::Settings& settings) override;
    bool Probe(std::string* card, bool* rays, std::string* why);
    bool SetFrameSize(int width, int height) override;
    int FrameWidth() const override { return fw_; }
    int FrameHeight() const override { return fh_; }
    int RenderWidth() const override { return rw_; }
    int RenderHeight() const override { return rh_; }
    gfx::TextureId CreateTexture(int width, int height) override;
    void UpdateTexture(gfx::TextureId id, const uint32_t* bgra, int pitchBytes) override;
    void DestroyTexture(gfx::TextureId id) override;
    void Clear(const RECT* rect, bool color, uint32_t argb, bool depth, float z) override;
    void SetSceneBox(const gfx::FrameRectF* box) override;
    void Draw(const gfx::DrawState& state, const gfx::Vertex* vertices, int count) override;
    void Overlay(const uint32_t* pixels, int pitchBytes, const RECT* rects, int count, const gfx::FrameRectF* place) override;
    gfx::PresentRect Present() override;
    bool ReadFrame(std::vector<uint32_t>& bgra, int& width, int& height) override;
    const char* Name() const override { return "Vulkan"; }
    gfx::RayScene* Rays() override { return rtOn_ ? this : nullptr; }

    // gfx::RayScene (vk_rays.cpp)
    uint32_t AddMesh(const gfx::RayCorner* corners, const gfx::RayTriangle* tris, uint32_t triCount, bool holes) override;
    bool UpdateMesh(uint32_t mesh, const gfx::RayCorner* corners, const gfx::RayTriangle* tris, uint32_t triCount) override;
    void SetTriangleSkin(uint32_t mesh, uint32_t tri, uint32_t skin) override;
    void SetSkins(const gfx::RaySkin* skins, uint32_t count) override;
    void RemoveMesh(uint32_t mesh) override;
    void SetMaterials(const gfx::RayMaterial* materials, uint32_t count) override;
    bool Trace(const gfx::RayFrame& frame, const gfx::RayInstance* instances, uint32_t instanceCount, const gfx::RayLight* lights, uint32_t lightCount) override;
    gfx::RayScene::Counts RayCounts() const override { return rtCounts_; }

private:
    // The pixel shaders, in the order of their SPIR-V in vk_renderer.cpp.
    enum Ps { kPsScene, kPsOverlay, kPsOverlayScaled, kPsPresent, kPsPrep, kPsLin, kPsLinMs, kPsAo, kPsAoBlur, kPsBloom, kPsFinal, kPsRelightMeter, kPsRelightAdapt, kPsCount };
    enum class Blend { Opaque, Premultiplied, Add };

    struct Image {
        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VkFormat format = VK_FORMAT_UNDEFINED;
        VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT;
        VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;   // what it is set up for at this point of the command list
        int w = 0, h = 0, mips = 1, samples = 1;
    };
    struct Tex {
        Image img;
        bool mips = false;
        bool used = false;
        bool filled = false;   // has contents (Direct3D hands out new textures zeroed; here that is done on first use)
    };
    struct Chunk {   // a block of memory the program writes and the graphics card reads
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        uint8_t* data = nullptr;
        VkDeviceSize size = 0;
    };
    struct Slice {   // a piece of a chunk
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceSize offset = 0;
        uint8_t* data = nullptr;
    };
    typedef std::array<uint64_t, 3> SetKey;
    static const int kMaxMarks = 16;
    struct FrameCtx {   // one of the two command lists and what only it uses
        VkQueryPool marks = VK_NULL_HANDLE;   // the graphics card's clock at the frame's steps, when times are asked for (Mark)
        int markCount = 0;
        const char* markNames[kMaxMarks] = {};
        bool marksTraced = false;             // the frame was ray traced
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        VkFence fence = VK_NULL_HANDLE;
        VkSemaphore acquired = VK_NULL_HANDLE, rendered = VK_NULL_HANDLE;
        bool pending = false;   // handed to the graphics card and not known to be finished
        std::vector<Chunk> chunks;
        size_t chunk = 0;
        VkDeviceSize used = 0;
        std::vector<VkDescriptorPool> pools;
        size_t pool = 0;
        std::map<SetKey, VkDescriptorSet> sceneSets;   // by texture, sampler and constants' chunk
        std::vector<Image> garbage;                    // destroyed textures this list may still draw with
    };

    // vk_renderer.cpp
    bool Ok(VkResult result, const char* what);
    void Lost(const char* what);
    void Mark(const char* step);
    bool rtSharesSaid_ = false;
    std::string deviceName_;          // the graphics card chosen
    void ReadMarks(FrameCtx& f);
    void SayTimes();
    bool ChooseDevice();
    bool CreateDevice();
    bool CreateFixedObjects();
    void DestroyAll();
    int MemoryType(uint32_t typeBits, VkMemoryPropertyFlags flags) const;
    bool MakeBuffer(VkDeviceSize size, VkBufferUsageFlags usage, VkMemoryPropertyFlags flags, VkBuffer* buffer, VkDeviceMemory* memory, uint8_t** data);
    bool MakeImage(Image& img, int w, int h, VkFormat format, VkImageUsageFlags usage, int samples = 1, int mips = 1,
                   VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT);
    void DestroyImage(Image& img);
    Slice Alloc(VkDeviceSize size, VkDeviceSize align);
    void BeginFrame();
    void BeginCommands();
    void WaitFrame(FrameCtx& f);
    bool Submit(VkSemaphore waitFor, VkSemaphore signal);
    bool SubmitAndWait();
    void Drain();
    void LayoutBarrier(VkImage image, VkImageAspectFlags aspect, VkImageLayout from, VkImageLayout to, VkPipelineStageFlags fromStage, VkAccessFlags fromAccess,
                       VkPipelineStageFlags toStage, VkAccessFlags toAccess, uint32_t firstMip, uint32_t mipCount);
    void ToLayout(Image& img, VkImageLayout to);
    void BeginPass(Image* color, Image* depth, const float* clearColor = nullptr);
    void EndPass();
    VkPipeline BuildPipeline(bool scene, int ps, VkPrimitiveTopology topology, const VkPipelineColorBlendAttachmentState& blend, VkFormat colorFormat, int samples);
    VkPipeline ScenePipeline(const gfx::DrawState& s);
    VkPipeline QuadPipeline(int ps, VkFormat format, Blend blend, int samples);
    void DestroyPipelines(std::unordered_map<uint64_t, VkPipeline>& pipelines);
    VkDescriptorSet AllocSet();
    void WriteSet(VkDescriptorSet set, VkBuffer vsConstants, VkBuffer psConstants, const VkImageView views[3], const VkImageLayout layouts[3], VkSampler sampler);
    bool EnsureSwapchain();
    bool CreateSwapchain(int clientW, int clientH);
    void DestroySwapchain();
    Image& Shown();

    // vk_draw.cpp
    void WantedRenderSize(int& w, int& h) const;
    bool WantsPost() const;
    void FillEmpty(Tex& t);
    VkRect2D RectIn(double l, double t, double r, double b, int w, int h) const;
    VkRect2D GameRectIn(const RECT& r, int tw, int th) const;
    VkViewport SceneViewport() const;
    void ClearScene(const float* color, const float* z, const VkRect2D* rect);
    void ClearColor(Image& img, const float color[4], const VkRect2D* rects, uint32_t count);
    VkSampler SamplerFor(const gfx::DrawState& s, bool hasMips);
    void UseScenePass();
    void ApplyState(const gfx::DrawState& s, const Tex* tex);
    void Flush();
    void DrawQuad(Image& to, int ps, Blend blend, const void* constants, size_t constantsBytes, Image* s0, Image* s1, Image* s2, VkSampler sampler,
                  const VkViewport& viewport, const VkRect2D* scissors, int scissorCount);

    // vk_picture.cpp
    bool CreateTargets(int width, int height);
    bool MakeTarget(Image& t, int w, int h, VkFormat format);
    void DestroyTargets();
    void Resolve();
    void ResolveFrame();
    void FinishScene();
    void RunPass(Image& to, int ps, gfx::PostCB& cb, int srcW, int srcH, Image* s0, Image* s1 = nullptr, Image* s2 = nullptr, const VkRect2D* scissor = nullptr,
                 Blend blend = Blend::Opaque);

    // vk_rays.cpp
    struct RtBuffer {   // a block of memory of the ray tracer's own
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        uint8_t* data = nullptr;       // where the program can write it
        VkDeviceSize size = 0;
        VkDeviceAddress address = 0;   // where the graphics card finds it
    };
    struct RtMesh {
        bool used = false, holes = false;
        uint32_t firstTri = 0, triCount = 0;
        VkAccelerationStructureKHR as = VK_NULL_HANDLE;
        int arena = -1;
        VkDeviceSize asOffset = 0, asSize = 0;
        VkDeviceAddress address = 0;
    };
    struct RtArena {   // memory the structures of many meshes lie in
        RtBuffer buffer;
        Ranges ranges;
    };
    struct RtFrame {   // what one of the two command lists uses for the ray-traced picture
        std::vector<RtBuffer> scratch;   // working memory for building structures
        size_t scratchAt = 0;
        VkDeviceSize scratchUsed = 0;
        RtBuffer instances, top, lights;
        uint32_t instanceCapacity = 0;
        VkAccelerationStructureKHR tlas = VK_NULL_HANDLE;
        VkDescriptorSet set = VK_NULL_HANDLE;
        VkDescriptorSet picSets[10] = {};  // for the steps that work on pictures only, one each
        int picUsed = 0;
        std::vector<RtMesh> dead;        // meshes removed while this list may still draw with them
        bool traced = false;
    };
    bool RtQuery(const std::vector<VkExtensionProperties>& extensions, std::string* whyNot);
    bool RtInit();
    void RtDestroy();
    bool RtBufferMake(RtBuffer& b, VkDeviceSize size, VkBufferUsageFlags usage, bool writable);
    void RtBufferFree(RtBuffer& b);
    VkDeviceAddress RtScratch(VkDeviceSize size);
    bool RtEnsureBounce(int divide);
    void RtDestroyBounce();
    void RtPass(VkPipeline pipe, VkPipelineLayout layout, VkDescriptorSet set, Image* const* to, int toCount, const VkRect2D& area);
    VkDescriptorSet RtPicSet(const void* constants, size_t constantsBytes, Image* const* from, int fromCount);
    bool RtPicPass(VkPipeline pipe, const void* constants, size_t constantsBytes, Image* const* from, int fromCount, Image* const* to, int toCount,
                   const VkRect2D& area);
    bool RtEnsureAir(int divide);
    void RtDestroyAir();
    bool RtFillNoise(bool pattern);
    bool RtBuildMesh(RtMesh& m, bool create);
    void RtFreeMesh(RtMesh& m);
    void RtBeginFrame();
    bool RtCreateTargets(int w, int h);
    void RtDestroyTargets();
    VkPipeline RtPipeline(VkShaderModule vs, VkShaderModule ps, VkPipelineLayout layout, VkPrimitiveTopology topology, const VkFormat* formats, int formatCount,
                          bool blendAlpha, bool depth, int samples);
    VkRect2D RtSceneRect() const;
    bool RtBuildTop(RtFrame& rf, const gfx::RayInstance* instances, uint32_t count);
    bool RtWriteLights(RtFrame& rf, const gfx::RayLight* lights, uint32_t count, float gridMin[4], int gridDims[4], VkDeviceSize* gridOffset, VkDeviceSize* gridBytes);

    HWND hwnd_ = nullptr;
    gfx::Settings set_;

    VkInstance instance_ = VK_NULL_HANDLE;
    VkSurfaceKHR surface_ = VK_NULL_HANDLE;
    VkPhysicalDevice gpu_ = VK_NULL_HANDLE;
    VkDevice dev_ = VK_NULL_HANDLE;
    uint32_t queueFamily_ = 0;
    VkQueue queue_ = VK_NULL_HANDLE;
    VkPhysicalDeviceMemoryProperties memory_ = {};
    VkPhysicalDeviceLimits limits_ = {};
    uint32_t version_ = 0;
    bool depthClamp_ = false, anisotropic_ = false;
    bool rectangularLines_ = false, bresenhamLines_ = false;   // the two ways of drawing a line the driver lets the renderer choose
    bool wideLines_ = false;                                   // and whether a line may be 1.4 pixels wide
    VkFormat bloomFormat_ = VK_FORMAT_B10G11R11_UFLOAT_PACK32;
    VkCommandPool commandPool_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkShaderModule sceneVs_ = VK_NULL_HANDLE, quadVs_ = VK_NULL_HANDLE, ps_[kPsCount] = {};
    VkSampler pointSampler_ = VK_NULL_HANDLE, linearSampler_ = VK_NULL_HANDLE;
    Image dummy_;   // bound where a shader has a texture slot it does not read from
    bool lost_ = false;

    // the window
    VkSwapchainKHR swap_ = VK_NULL_HANDLE;
    VkFormat swapFormat_ = VK_FORMAT_UNDEFINED;
    std::vector<VkImage> swapImages_;
    std::vector<VkImageView> swapViews_;
    int swapW_ = 0, swapH_ = 0;       // the size of the window's pictures
    int clientW_ = 0, clientH_ = 0;   // the window's size they were made for
    bool swapStale_ = false;          // the window changed: they have to be made again
    int presents_ = 0;                // frames shown so far
    // HWRT_VK_TIMES=1: how long each step of a frame takes on the graphics card, said at the end
    struct StepTime {
        const char* step;
        double ms;
    };
    bool timing_ = false;
    std::vector<StepTime> tracedTimes_, plainTimes_;
    int tracedTimed_ = 0, plainTimed_ = 0;
    std::wstring windowShot_;         // [test] see Init: where the window's own picture is saved, at which frames
    std::vector<int> windowShotFrames_;
    bool swapReadable_ = false;

    // the two command lists
    FrameCtx frames_[2];
    int cur_ = 0;
    VkCommandBuffer cmd_ = VK_NULL_HANDLE;   // the one being recorded
    bool inPass_ = false;
    Image* passColor_ = nullptr;
    Image* passDepth_ = nullptr;
    VkPipeline boundPipeline_ = VK_NULL_HANDLE;
    VkDescriptorSet boundSet_ = VK_NULL_HANDLE;
    VkDeviceSize boundOffset_ = 0;
    bool viewportSet_ = false;   // the 3D view's viewport is set in this pass
    Slice quadSlice_;            // quad_vs's constants, the same for every rectangle drawn
    Slice drawSlice_;            // the current batch's constants

    std::unordered_map<uint64_t, VkPipeline> scenePipes_, quadPipes_;
    std::unordered_map<uint32_t, VkSampler> samplers_;

    VkBuffer readBuffer_ = VK_NULL_HANDLE;   // for reading the frame back (captures)
    VkDeviceMemory readMemory_ = VK_NULL_HANDLE;
    uint8_t* readData_ = nullptr;
    VkDeviceSize readSize_ = 0;

    // From here on: the same as in the Direct3D 11 renderer.
    int fw_ = 0, fh_ = 0;   // the game's resolution: vertex positions, clear rectangles, the overlay
    int rw_ = 0, rh_ = 0;   // the frame's resolution: what is shown
    int sw_ = 0, sh_ = 0;   // the 3D view's resolution: the frame's, or larger when supersampling
    int samples_ = 1;
    Image color_, depth_, resolved_, overlay_;
    bool frameResolved_ = false;

    std::vector<Tex> textures_;
    std::vector<gfx::Vertex> batch_;
    gfx::DrawState batchState_;
    bool boxed_ = false;   // see SetSceneBox
    gfx::FrameRectF box_ = {};
    bool haveApplied_ = false;
    gfx::DrawState applied_;
    gfx::DrawCB cbShadow_ = {};
    bool cbValid_ = false;
    unsigned unknownTextureWarnings_ = 0;
    std::vector<VkBufferImageCopy> regions_;
    std::vector<VkRect2D> rects_;

    // The optional picture passes (FinishScene).
    bool post_ = false;
    bool aoOn_ = false, bloomOn_ = false;
    VkFormat sceneFormat_ = VK_FORMAT_B8G8R8A8_UNORM;
    bool sceneDirty_ = false;     // 3D was drawn since the view was last finished
    bool hudThisFrame_ = false;   // 2D was laid over the frame since the last present
    bool warnedLate3d_ = false;
    bool late_ = false;           // 3D was drawn after this frame's 2D: see FinishScene
    float lateX0_ = 0, lateY0_ = 0, lateX1_ = 0, lateY1_ = 0;   // what that 3D covers, in the game's pixels
    Image out_;                   // the frame as shown: the finished 3D view with the 2D over it
    Image prep_;                  // the view at the frame's size, debanded
    Image dist_, aoA_, aoB_;      // distance from the viewer; occlusion, and its blur's other half
    std::vector<Image> bloom_;    // the glow's chain of ever smaller pictures
    double fitN_ = 0, fitW_ = 0, fitY_ = 0, fitWW_ = 0, fitWY_ = 0;
    float fitNear_ = 0.0f, fitScale_ = 0.0f;   // distance = near + depth * depth * scale; scale 0 = not known yet
    uint32_t hazeColor_ = 0;                   // the fog colour of this frame's 3D: the colour of the sky

    // Ray tracing (vk_rays.cpp).
    bool rtDevice_ = false;   // the device was opened with ray tracing
    bool rtOn_ = false;       // and everything the ray-traced picture needs could be made
    VkDeviceSize rtScratchAlign_ = 256;
    std::vector<RtMesh> rtMeshes_;       // [0] is never used: 0 means "no mesh"
    RtBuffer rtCorners_, rtTris_, rtMaterials_, rtSkins_;
    uint32_t rtSkinCount_ = 0;
    uint32_t rtTriCapacity_ = 0;
    Ranges rtTriRanges_;
    std::vector<RtArena> rtArenas_;
    RtFrame rtFrames_[2];
    VkDescriptorSetLayout rtSetLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout rtLayout_ = VK_NULL_HANDLE;
    VkDescriptorPool rtPool_ = VK_NULL_HANDLE;
    VkShaderModule rtVs_ = VK_NULL_HANDLE, rtRelightPs_ = VK_NULL_HANDLE;
    VkPipeline rtRelightPipe_ = VK_NULL_HANDLE;
    // Bounced light and reflections: the shaders that trace them, settle and smooth them and
    // join them to the rest, which read pictures only (their own layout).
    VkDescriptorSetLayout rtPicSetLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout rtPicLayout_ = VK_NULL_HANDLE;
    VkShaderModule rtBouncePs_ = VK_NULL_HANDLE, rtSettlePs_ = VK_NULL_HANDLE, rtSmoothPs_ = VK_NULL_HANDLE, rtJoinPs_ = VK_NULL_HANDLE;
    VkPipeline rtRelightWidePipe_ = VK_NULL_HANDLE, rtBouncePipe_ = VK_NULL_HANDLE, rtSettlePipe_ = VK_NULL_HANDLE, rtSmoothPipe_ = VK_NULL_HANDLE,
               rtJoinPipe_ = VK_NULL_HANDLE;
    Image rtNormals_, rtAlbedo_, rtProps_;   // what surface each pixel of the view shows (relight_ps.hlsl)
    Image rtFull_;                           // the light with bounced light and reflections added
    Image rtRawB_, rtRawM_;                  // bounced and mirrored light as the rays found it this frame (smaller than the view by rtBounceDivide_)
    Image rtWasB_[2], rtWasM_[2];            // settled over time: this frame's and the last one's
    Image rtTmpB_[2], rtTmpM_[2];            // smoothed across the picture
    int rtBounceDivide_ = 0;                 // 0 = those pictures are not there
    int rtWasCur_ = 0;
    bool rtWasValid_ = false;
    bool rtBounceRefused_ = false;
    std::unordered_map<uint64_t, VkPipeline> rtOutPipes_;   // by the 3D view's format and samples
    // The air: clouds as a volume and haze that catches light (relight_air_ps.hlsl).
    VkShaderModule rtAirPs_ = VK_NULL_HANDLE, rtOutPs_ = VK_NULL_HANDLE;
    VkPipeline rtAirPipe_ = VK_NULL_HANDLE;
    Image rtNoise_;                          // the clouds' pattern (cloud_pattern.h), in three dimensions
    int rtNoiseState_ = 0;                   // 0 not filled; 1 blank (nothing has needed it yet); 2 the pattern
    Image rtAirC_[2], rtAirH_[2];            // the clouds and the caught light, this frame's and the last one's (smaller than the view by rtAirDivide_)
    int rtAirDivide_ = 0;                    // 0 = those pictures are not there
    int rtAirCur_ = 0;
    float rtCloudAtWas_[3] = {0.0f, 0.0f, 0.0f};   // where the eye was in the clouds' pattern in the frame before
    bool rtAirValid_ = false, rtAirRefused_ = false;
    VkSampler rtSampler_ = VK_NULL_HANDLE;
    Image rtLight_, rtDepth_;   // the ray-traced picture: light, and the game's depth
    Image rtSeen_[2];           // what each pixel's point saw of the sun and the sky, this frame's and the last one's (relight_ps.hlsl)
    int rtSeenCur_ = 0;
    bool rtSeenValid_ = false;
    Image rtMeter_;             // how bright the view is, part by part
    Image rtAdapt_[2];          // the exposure in use, this frame's and the last one's
    int rtAdaptCur_ = 0;
    bool rtAdaptValid_ = false;
    bool rtTracedFrame_ = false;   // this frame's 3D view is the ray-traced one
    gfx::RayScene::Counts rtCounts_;
    unsigned rtWarnings_ = 0;
};

}  // namespace hw::render
