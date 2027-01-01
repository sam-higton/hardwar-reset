// The Vulkan renderer: the ray-traced picture (gfx/ray_scene.h). See vk_renderer.h.
//
// What the graphics card needs to trace rays is a "structure" over the triangles it may hit: a
// tree it can walk quickly. There is one per mesh, built once when the mesh is handed over, and
// one over all the meshes placed in a frame, built anew for every frame (the placements change;
// the meshes do not). The triangles' corners, with the directions and texture coordinates the
// shading needs, lie in one block of memory for all meshes, so the shader finds a hit triangle
// by one number.
//
// A frame's ray-traced picture is made in steps:
//   relight   one ray through every pixel of the 3D view and the rays that light what it hits
//             (shaders/relight_ps.hlsl): light, the depth the game would have given, and what
//             surface the pixel shows
//   bounce    where asked for: the light that reaches those surfaces by way of others, and
//             what they mirror (relight_bounce_ps.hlsl), in a picture that may be smaller
//   settle    that grainy picture averaged with the frames before (relight_settle_ps.hlsl)
//   smooth    and across itself, a few times over (relight_smooth_ps.hlsl)
//   join      added to the first step's light (relight_join_ps.hlsl)
//   air       where asked for: clouds as a volume and the light the haze catches, along each
//             pixel's ray, in a smaller picture, averaged with the frames before (relight_air_ps.hlsl)
//   meter     how bright that picture is, and the exposure that follows it
//   out       the light brought to the screen's range, the game's haze laid over it, then the
//             air, drawn into the 3D view with the game's depth (relight_out_ps.hlsl)
// after which the game's own triangles that are not part of the captured scene go on top.
#include "vk_renderer.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>

#include "cloud_pattern.h"
#include "common/log.h"
#include "shaders_vk/relight_air_ps.h"
#include "shaders_vk/relight_bounce_ps.h"
#include "shaders_vk/relight_join_ps.h"
#include "shaders_vk/relight_out_ps.h"
#include "shaders_vk/relight_ps.h"
#include "shaders_vk/relight_settle_ps.h"
#include "shaders_vk/relight_smooth_ps.h"
#include "shaders_vk/rt_vs.h"

namespace hw::render {

using namespace hw::gfx;
using namespace hw::vk;

namespace {

const uint32_t kRayTextures = 2048;              // as the array in relight_ps.hlsl
const uint32_t kFirstTriangles = 1u << 17;       // room for this many triangles at first; doubled when it runs out
const uint32_t kMaxMaterials = 4096;
const uint32_t kMaxSkins = 8192;
const VkDeviceSize kArenaBytes = 4u << 20;
const VkDeviceSize kScratchBytes = 8u << 20;
const VkDeviceSize kConstantsBytes = 256;        // as in vk_renderer.cpp
const int kGridCells = 32, kGridCellsUp = 12;    // the lights' grid, at most
const size_t kMaxGridEntries = 1u << 20;
const uint32_t kRayBindings = 19;                // as the bindings in relight_common.hlsli
const uint32_t kPicImages = 8;                   // pictures a step that works on pictures only may read
const int kPicSets = 10;                         // such steps in a frame, at most (as RtFrame::picSets)
const int kNoiseSize = 64;                       // the clouds' pattern, each way
const float kSettleAir = 8.0f;                   // over how many frames the air's picture is averaged
const float kSettleBounced = 24.0f;              // over how many frames bounced light is averaged
const float kSettleMirrored = 12.0f;             // and reflections, on a rough surface (fewer on a smooth one)

// Matches cbuffer RayCB in shaders/relight_frame.hlsli.
struct RayCB {
    float camRight[4], camUp[4], camForward[4], centre[4], viewport[4], frame[4];
    float sunDir[4], sunColour[4], skyColour[4], skyReach[4], ambient[4], gridMin[4];
    int32_t gridDims[4], mode[4];
    float cabin[4];
    float prevRight[4], prevUp[4], prevForward[4], prevMoved[4];
    float bounce[4], haze[4], skyShown[4], smooth[4];
    float cloud[4], cloudAt[4], cloudSun[4], cloudSky[4], air[4], airSun[4], fogShown[4], airWas[4], cloudWas[4];
};
static_assert(sizeof(RayCB) == 512, "RayCB layout");

// Matches cbuffer MeterCB in shaders/relight_meter_ps.hlsl.
struct MeterCB {
    float rect[4];        // the 3D view inside the light's picture: u0, v0, u1, v1
    float cell[4];        // one pixel of the metering picture in the light's, in u and v
};

// Matches cbuffer AdaptCB in shaders/relight_adapt_ps.hlsl.
struct AdaptCB {
    float params[4];      // how far the exposure moves toward its target this frame (1 = all the way); the target brightness; the least and the most exposure
};

const int kMeterSize = 64;             // as the loops in relight_adapt_ps.hlsl
const float kExposureKey = 0.12f;      // how bright the picture is made on average, before night is let be darker
const float kExposureMin = 0.03f, kExposureMax = 24.0f;
const float kAdaptPerSecond = 2.5f;    // how fast the exposure follows

VkViewport Viewport(float x, float y, float w, float h) { return VkViewport{x, y + h, w, -h, 0.0f, 1.0f}; }   // see vk_draw.cpp

VkDeviceSize AlignUp(VkDeviceSize v, VkDeviceSize a) { return (v + a - 1) / a * a; }

}  // namespace

// ---- pieces of a stretch of numbers ----------------------------------------------------------

bool Ranges::Take(uint64_t size, uint64_t* at) {
    for (size_t i = 0; i < free.size(); ++i) {
        if (free[i].second < size) continue;
        *at = free[i].first;
        free[i].first += size;
        free[i].second -= size;
        if (free[i].second == 0) free.erase(free.begin() + (ptrdiff_t)i);
        return true;
    }
    return false;
}

void Ranges::Give(uint64_t at, uint64_t size) {
    if (size == 0) return;
    size_t i = 0;
    while (i < free.size() && free[i].first < at) ++i;
    free.insert(free.begin() + (ptrdiff_t)i, std::make_pair(at, size));
    if (i + 1 < free.size() && free[i].first + free[i].second == free[i + 1].first) {
        free[i].second += free[i + 1].second;
        free.erase(free.begin() + (ptrdiff_t)i + 1);
    }
    if (i > 0 && free[i - 1].first + free[i - 1].second == free[i].first) {
        free[i - 1].second += free[i].second;
        free.erase(free.begin() + (ptrdiff_t)i);
    }
}

// ---- start-up ----------------------------------------------------------------------------------

// Whether this card and its driver can trace rays the way the renderer does it.
bool VulkanBackend::RtQuery(const std::vector<VkExtensionProperties>& extensions, std::string* whyNot) {
    char off[8] = "";
    if (GetEnvironmentVariableA("HWRT_VK_NO_RAYS", off, sizeof(off)) > 0 && off[0] == '1') {   // for testing what happens without
        *whyNot = "switched off by HWRT_VK_NO_RAYS";
        return false;
    }
    bool structures = false, query = false, deferred = false;
    for (const VkExtensionProperties& e : extensions) {
        structures = structures || strcmp(e.extensionName, VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME) == 0;
        query = query || strcmp(e.extensionName, VK_KHR_RAY_QUERY_EXTENSION_NAME) == 0;
        deferred = deferred || strcmp(e.extensionName, VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME) == 0;
    }
    if (!structures || !query || !deferred) {
        *whyNot = "this graphics card or its driver has no ray tracing";
        return false;
    }
    VkPhysicalDeviceRayQueryFeaturesKHR rq = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR};
    VkPhysicalDeviceAccelerationStructureFeaturesKHR as = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR};
    as.pNext = &rq;
    VkPhysicalDeviceVulkan12Features f12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    f12.pNext = &as;
    VkPhysicalDeviceFeatures2 f = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    f.pNext = &f12;
    vkGetPhysicalDeviceFeatures2(gpu_, &f);
    if (!as.accelerationStructure || !rq.rayQuery) {
        *whyNot = "the graphics driver has ray tracing switched off";
        return false;
    }
    if (!f12.bufferDeviceAddress || !f12.shaderSampledImageArrayNonUniformIndexing || !f12.descriptorBindingPartiallyBound) {
        *whyNot = "the graphics driver lacks what the ray-traced picture's textures need";
        return false;
    }
    return true;
}

bool VulkanBackend::RtBufferMake(RtBuffer& b, VkDeviceSize size, VkBufferUsageFlags usage, bool writable) {
    b = RtBuffer();
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = size;
    bi.usage = usage;
    bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(dev_, &bi, nullptr, &b.buffer) != VK_SUCCESS) {
        b = RtBuffer();
        return false;
    }
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(dev_, b.buffer, &req);
    const VkMemoryPropertyFlags host = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    int type = -1;
    if (writable) {
        type = MemoryType(req.memoryTypeBits, host | VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);   // on the card and writable from here, where there is such memory
        if (type < 0) type = MemoryType(req.memoryTypeBits, host);
    } else {
        type = MemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (type < 0) type = MemoryType(req.memoryTypeBits, 0);
    }
    VkMemoryAllocateFlagsInfo flags = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO};
    flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    if (usage & VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT) ai.pNext = &flags;
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = (uint32_t)std::max(type, 0);
    void* mapped = nullptr;
    if (type < 0 || vkAllocateMemory(dev_, &ai, nullptr, &b.memory) != VK_SUCCESS || vkBindBufferMemory(dev_, b.buffer, b.memory, 0) != VK_SUCCESS ||
        (writable && vkMapMemory(dev_, b.memory, 0, VK_WHOLE_SIZE, 0, &mapped) != VK_SUCCESS)) {
        RtBufferFree(b);
        return false;
    }
    b.data = (uint8_t*)mapped;
    b.size = size;
    if (usage & VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT) {
        VkBufferDeviceAddressInfo ad = {VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
        ad.buffer = b.buffer;
        b.address = vkGetBufferDeviceAddress(dev_, &ad);
    }
    return true;
}

void VulkanBackend::RtBufferFree(RtBuffer& b) {
    if (b.buffer) vkDestroyBuffer(dev_, b.buffer, nullptr);
    if (b.memory) vkFreeMemory(dev_, b.memory, nullptr);
    b = RtBuffer();
}

bool VulkanBackend::RtInit() {
    VkPhysicalDeviceAccelerationStructurePropertiesKHR ap = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR};
    VkPhysicalDeviceProperties2 p2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    p2.pNext = &ap;
    vkGetPhysicalDeviceProperties2(gpu_, &p2);
    rtScratchAlign_ = std::max<VkDeviceSize>(ap.minAccelerationStructureScratchOffsetAlignment, 16);

    // What the relight shader reads: see the bindings in relight_ps.hlsl.
    VkDescriptorSetLayoutBinding bindings[kRayBindings] = {};
    const VkDescriptorType types[kRayBindings] = {
        VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
        VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,             VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_SAMPLER,
        VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,  VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,             VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,  VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
        VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,  VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,              VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,  VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
        VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,  VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,              VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE};
    VkDescriptorBindingFlags bindingFlags[kRayBindings] = {};
    for (uint32_t i = 0; i < kRayBindings; ++i) {
        bindings[i].binding = i;
        bindings[i].descriptorType = types[i];
        bindings[i].descriptorCount = i == 8 ? kRayTextures : 1;
        bindings[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    }
    bindingFlags[8] = VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT;
    VkDescriptorSetLayoutBindingFlagsCreateInfo bfi = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO};
    bfi.bindingCount = kRayBindings;
    bfi.pBindingFlags = bindingFlags;
    VkDescriptorSetLayoutCreateInfo sli = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    sli.pNext = &bfi;
    sli.bindingCount = kRayBindings;
    sli.pBindings = bindings;
    if (!Ok(vkCreateDescriptorSetLayout(dev_, &sli, nullptr, &rtSetLayout_), "creating the ray tracing layout")) return false;
    VkPipelineLayoutCreateInfo pli = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pli.setLayoutCount = 1;
    pli.pSetLayouts = &rtSetLayout_;
    if (!Ok(vkCreatePipelineLayout(dev_, &pli, nullptr, &rtLayout_), "creating the ray tracing layout")) return false;

    // What the steps that work on pictures only read: the frame's numbers and up to kPicImages pictures.
    {
        VkDescriptorSetLayoutBinding pb[1 + kPicImages] = {};
        for (uint32_t i = 0; i < 1 + kPicImages; ++i) {
            pb[i].binding = i;
            pb[i].descriptorType = i == 0 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
            pb[i].descriptorCount = 1;
            pb[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        }
        VkDescriptorSetLayoutCreateInfo psl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        psl.bindingCount = 1 + kPicImages;
        psl.pBindings = pb;
        if (!Ok(vkCreateDescriptorSetLayout(dev_, &psl, nullptr, &rtPicSetLayout_), "creating the ray tracing layout")) return false;
        VkPipelineLayoutCreateInfo ppl = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        ppl.setLayoutCount = 1;
        ppl.pSetLayouts = &rtPicSetLayout_;
        if (!Ok(vkCreatePipelineLayout(dev_, &ppl, nullptr, &rtPicLayout_), "creating the ray tracing layout")) return false;
    }

    const VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 2 + 2 * kPicSets},
                                          {VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 2},
                                          {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 12},
                                          {VK_DESCRIPTOR_TYPE_SAMPLER, 2},
                                          // (the textures at binding 8, and a picture at each binding from 10 on; some drivers hold a pool to its sizes, some do not)
                                          {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 2 * (kRayTextures + (kRayBindings - 10)) + 2 * kPicSets * kPicImages}};
    VkDescriptorPoolCreateInfo pi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.maxSets = 2 + 2 * kPicSets;
    pi.poolSizeCount = (uint32_t)std::size(sizes);
    pi.pPoolSizes = sizes;
    if (!Ok(vkCreateDescriptorPool(dev_, &pi, nullptr, &rtPool_), "creating the ray tracing descriptor pool")) return false;
    for (RtFrame& rf : rtFrames_) {
        VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = rtPool_;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &rtSetLayout_;
        if (!Ok(vkAllocateDescriptorSets(dev_, &ai, &rf.set), "creating a ray tracing descriptor set")) return false;
        for (int i = 0; i < kPicSets; ++i) {
            ai.pSetLayouts = &rtPicSetLayout_;
            if (!Ok(vkAllocateDescriptorSets(dev_, &ai, &rf.picSets[i]), "creating a ray tracing descriptor set")) return false;
        }
    }

    auto module = [&](const unsigned char* bytes, size_t size, VkShaderModule* out) {
        std::vector<uint32_t> words(size / 4);
        memcpy(words.data(), bytes, words.size() * 4);
        VkShaderModuleCreateInfo smi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        smi.codeSize = words.size() * 4;
        smi.pCode = words.data();
        return vkCreateShaderModule(dev_, &smi, nullptr, out) == VK_SUCCESS;
    };
    if (!module(g_vk_rt_vs, sizeof(g_vk_rt_vs), &rtVs_) || !module(g_vk_relight_ps, sizeof(g_vk_relight_ps), &rtRelightPs_) ||
        !module(g_vk_relight_bounce_ps, sizeof(g_vk_relight_bounce_ps), &rtBouncePs_) || !module(g_vk_relight_settle_ps, sizeof(g_vk_relight_settle_ps), &rtSettlePs_) ||
        !module(g_vk_relight_smooth_ps, sizeof(g_vk_relight_smooth_ps), &rtSmoothPs_) || !module(g_vk_relight_join_ps, sizeof(g_vk_relight_join_ps), &rtJoinPs_) ||
        !module(g_vk_relight_air_ps, sizeof(g_vk_relight_air_ps), &rtAirPs_) || !module(g_vk_relight_out_ps, sizeof(g_vk_relight_out_ps), &rtOutPs_)) {
        LOGE("vulkan: the ray tracing shaders could not be created");
        return false;
    }

    // every texture of the game's is read through this one: smooth, repeating, with its smaller levels
    VkSamplerCreateInfo si = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.minFilter = si.magFilter = VK_FILTER_LINEAR;
    si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    si.maxLod = VK_LOD_CLAMP_NONE;
    si.maxAnisotropy = 1.0f;
    if (anisotropic_) {
        si.anisotropyEnable = VK_TRUE;
        si.maxAnisotropy = std::min(8.0f, limits_.maxSamplerAnisotropy);
    }
    if (!Ok(vkCreateSampler(dev_, &si, nullptr, &rtSampler_), "creating a sampler")) return false;

    rtTriCapacity_ = kFirstTriangles;
    const VkBufferUsageFlags geometry = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
                                        VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
    if (!RtBufferMake(rtCorners_, (VkDeviceSize)rtTriCapacity_ * 3 * sizeof(RayCorner), geometry, true) ||
        !RtBufferMake(rtTris_, (VkDeviceSize)rtTriCapacity_ * sizeof(RayTriangle), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true) ||
        !RtBufferMake(rtMaterials_, (VkDeviceSize)kMaxMaterials * sizeof(RayMaterial), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true) ||
        !RtBufferMake(rtSkins_, (VkDeviceSize)kMaxSkins * sizeof(RaySkin), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true)) {
        LOGE("vulkan: no memory for the ray-traced scene");
        return false;
    }
    memset(rtMaterials_.data, 0, (size_t)rtMaterials_.size);
    memset(rtSkins_.data, 0, (size_t)rtSkins_.size);
    rtSkinCount_ = 0;
    rtTriRanges_.Reset(rtTriCapacity_);
    rtMeshes_.assign(1, RtMesh());

    // light, depth, what is carried to the next frame; and, where bounced light is traced, what surface each pixel shows
    const VkFormat formats[6] = {VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_R32G32_SFLOAT, VK_FORMAT_R16G16B16A16_SFLOAT,
                                 VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_R8G8B8A8_SRGB, VK_FORMAT_R8G8B8A8_UNORM};
    const VkFormat light[2] = {VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_R16G16B16A16_SFLOAT};
    const VkPrimitiveTopology list = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    rtRelightPipe_ = RtPipeline(rtVs_, rtRelightPs_, rtLayout_, list, formats, 3, false, false, 1);
    rtRelightWidePipe_ = RtPipeline(rtVs_, rtRelightPs_, rtLayout_, list, formats, 6, false, false, 1);
    rtBouncePipe_ = RtPipeline(rtVs_, rtBouncePs_, rtLayout_, list, light, 2, false, false, 1);
    rtSettlePipe_ = RtPipeline(rtVs_, rtSettlePs_, rtPicLayout_, list, light, 2, false, false, 1);
    rtSmoothPipe_ = RtPipeline(rtVs_, rtSmoothPs_, rtPicLayout_, list, light, 2, false, false, 1);
    rtJoinPipe_ = RtPipeline(rtVs_, rtJoinPs_, rtPicLayout_, list, light, 1, false, false, 1);
    rtAirPipe_ = RtPipeline(rtVs_, rtAirPs_, rtLayout_, list, light, 2, false, false, 1);
    if (!rtRelightPipe_) return false;

    // The clouds' pattern: a small picture in three dimensions, filled when it is first needed.
    {
        VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ci.imageType = VK_IMAGE_TYPE_3D;
        ci.format = VK_FORMAT_R8G8B8A8_UNORM;
        ci.extent = {(uint32_t)kNoiseSize, (uint32_t)kNoiseSize, (uint32_t)kNoiseSize};
        ci.mipLevels = 1;
        ci.arrayLayers = 1;
        ci.samples = VK_SAMPLE_COUNT_1_BIT;
        ci.tiling = VK_IMAGE_TILING_OPTIMAL;
        ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        rtNoise_ = Image();
        bool ok = vkCreateImage(dev_, &ci, nullptr, &rtNoise_.image) == VK_SUCCESS;
        if (ok) {
            VkMemoryRequirements req;
            vkGetImageMemoryRequirements(dev_, rtNoise_.image, &req);
            int type = MemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
            if (type < 0) type = MemoryType(req.memoryTypeBits, 0);
            VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
            ai.allocationSize = req.size;
            ai.memoryTypeIndex = (uint32_t)std::max(type, 0);
            VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            vi.image = rtNoise_.image;
            vi.viewType = VK_IMAGE_VIEW_TYPE_3D;
            vi.format = ci.format;
            vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            ok = type >= 0 && vkAllocateMemory(dev_, &ai, nullptr, &rtNoise_.memory) == VK_SUCCESS &&
                 vkBindImageMemory(dev_, rtNoise_.image, rtNoise_.memory, 0) == VK_SUCCESS && vkCreateImageView(dev_, &vi, nullptr, &rtNoise_.view) == VK_SUCCESS;
        }
        if (!ok) {
            LOGE("vulkan: the clouds' pattern could not be made; ray tracing stays off");
            return false;
        }
        rtNoise_.format = ci.format;
        rtNoise_.w = rtNoise_.h = kNoiseSize;
        rtNoiseState_ = 0;
    }
    if (!rtRelightWidePipe_ || !rtBouncePipe_ || !rtSettlePipe_ || !rtSmoothPipe_ || !rtJoinPipe_) {
        LOGE("vulkan: the steps for bounced light and reflections could not be made; the ray-traced picture is without them");
        rtBounceRefused_ = true;
    }
    if (!rtAirPipe_) {
        LOGE("vulkan: the step for clouds and lit haze could not be made; the clouds and the haze are the game's own");
        rtAirRefused_ = true;
    }
    return true;
}

void VulkanBackend::RtDestroy() {
    RtDestroyTargets();
    for (RtFrame& rf : rtFrames_) {
        for (RtMesh& m : rf.dead) RtFreeMesh(m);
        rf.dead.clear();
        if (rf.tlas) vkDestroyAccelerationStructureKHR(dev_, rf.tlas, nullptr);
        for (RtBuffer& s : rf.scratch) RtBufferFree(s);
        RtBufferFree(rf.instances);
        RtBufferFree(rf.top);
        RtBufferFree(rf.lights);
        rf = RtFrame();
    }
    for (RtMesh& m : rtMeshes_)
        if (m.used && m.as) vkDestroyAccelerationStructureKHR(dev_, m.as, nullptr);
    rtMeshes_.clear();
    for (RtArena& a : rtArenas_) RtBufferFree(a.buffer);
    rtArenas_.clear();
    RtBufferFree(rtCorners_);
    RtBufferFree(rtTris_);
    RtBufferFree(rtMaterials_);
    RtBufferFree(rtSkins_);
    DestroyImage(rtNoise_);
    rtNoiseState_ = 0;
    for (VkPipeline* p : {&rtRelightPipe_, &rtRelightWidePipe_, &rtBouncePipe_, &rtSettlePipe_, &rtSmoothPipe_, &rtJoinPipe_, &rtAirPipe_}) {
        if (*p) vkDestroyPipeline(dev_, *p, nullptr);
        *p = VK_NULL_HANDLE;
    }
    DestroyPipelines(rtOutPipes_);
    if (rtSampler_) vkDestroySampler(dev_, rtSampler_, nullptr);
    if (rtVs_) vkDestroyShaderModule(dev_, rtVs_, nullptr);
    for (VkShaderModule* m : {&rtRelightPs_, &rtBouncePs_, &rtSettlePs_, &rtSmoothPs_, &rtJoinPs_, &rtAirPs_, &rtOutPs_}) {
        if (*m) vkDestroyShaderModule(dev_, *m, nullptr);
        *m = VK_NULL_HANDLE;
    }
    if (rtPool_) vkDestroyDescriptorPool(dev_, rtPool_, nullptr);
    if (rtLayout_) vkDestroyPipelineLayout(dev_, rtLayout_, nullptr);
    if (rtPicLayout_) vkDestroyPipelineLayout(dev_, rtPicLayout_, nullptr);
    if (rtSetLayout_) vkDestroyDescriptorSetLayout(dev_, rtSetLayout_, nullptr);
    if (rtPicSetLayout_) vkDestroyDescriptorSetLayout(dev_, rtPicSetLayout_, nullptr);
    rtSampler_ = VK_NULL_HANDLE;
    rtVs_ = VK_NULL_HANDLE;
    rtPool_ = VK_NULL_HANDLE;
    rtLayout_ = rtPicLayout_ = VK_NULL_HANDLE;
    rtSetLayout_ = rtPicSetLayout_ = VK_NULL_HANDLE;
    rtOn_ = false;
}

// A pipeline that draws one shape over a picture: see BuildPipeline. Here with any number of
// pictures drawn into at once, and optionally writing (and testing against) the depth buffer.
VkPipeline VulkanBackend::RtPipeline(VkShaderModule vs, VkShaderModule ps, VkPipelineLayout layout, VkPrimitiveTopology topology, const VkFormat* formats,
                                     int formatCount, bool blendAlpha, bool depth, int samples) {
    VkPipelineShaderStageCreateInfo stages[2] = {};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vs;
    stages[0].pName = "main";
    stages[1] = stages[0];
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = ps;
    VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = topology;
    VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = 1;
    vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.frontFace = VK_FRONT_FACE_CLOCKWISE;
    rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = (VkSampleCountFlagBits)samples;
    VkPipelineDepthStencilStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    ds.depthTestEnable = VK_TRUE;
    ds.depthWriteEnable = VK_TRUE;
    ds.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
    VkPipelineColorBlendAttachmentState att[8] = {};
    for (int i = 0; i < formatCount; ++i) {
        att[i].blendEnable = blendAlpha ? VK_TRUE : VK_FALSE;
        att[i].srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
        att[i].dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        att[i].srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        att[i].dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        att[i].colorBlendOp = att[i].alphaBlendOp = VK_BLEND_OP_ADD;
        att[i].colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    }
    VkPipelineColorBlendStateCreateInfo cb = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = (uint32_t)formatCount;
    cb.pAttachments = att;
    const VkDynamicState dynamic[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dy = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dy.dynamicStateCount = 2;
    dy.pDynamicStates = dynamic;
    VkPipelineRenderingCreateInfo ri = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    ri.colorAttachmentCount = (uint32_t)formatCount;
    ri.pColorAttachmentFormats = formats;
    ri.depthAttachmentFormat = depth ? VK_FORMAT_D32_SFLOAT : VK_FORMAT_UNDEFINED;

    VkGraphicsPipelineCreateInfo ci = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    ci.pNext = &ri;
    ci.stageCount = 2;
    ci.pStages = stages;
    ci.pVertexInputState = &vi;
    ci.pInputAssemblyState = &ia;
    ci.pViewportState = &vp;
    ci.pRasterizationState = &rs;
    ci.pMultisampleState = &ms;
    ci.pDepthStencilState = depth ? &ds : nullptr;
    ci.pColorBlendState = &cb;
    ci.pDynamicState = &dy;
    ci.layout = layout;
    VkPipeline p = VK_NULL_HANDLE;
    if (!Ok(vkCreateGraphicsPipelines(dev_, VK_NULL_HANDLE, 1, &ci, nullptr, &p), "creating a ray tracing pipeline")) return VK_NULL_HANDLE;
    return p;
}

// ---- the frame's pictures -----------------------------------------------------------------------

bool VulkanBackend::RtCreateTargets(int w, int h) {
    RtDestroyTargets();
    if (!rtOn_) return true;
    const VkImageUsageFlags target = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    bool ok = MakeImage(rtLight_, w, h, VK_FORMAT_R16G16B16A16_SFLOAT, target) && MakeImage(rtDepth_, w, h, VK_FORMAT_R32G32_SFLOAT, target) &&
              MakeImage(rtSeen_[0], w, h, VK_FORMAT_R16G16B16A16_SFLOAT, target) && MakeImage(rtSeen_[1], w, h, VK_FORMAT_R16G16B16A16_SFLOAT, target) &&
              MakeImage(rtMeter_, kMeterSize, kMeterSize, VK_FORMAT_R16G16B16A16_SFLOAT, target) &&
              MakeImage(rtAdapt_[0], 1, 1, VK_FORMAT_R16G16B16A16_SFLOAT, target) && MakeImage(rtAdapt_[1], 1, 1, VK_FORMAT_R16G16B16A16_SFLOAT, target);
    if (!ok) {
        LOGE("vulkan: cannot create the %dx%d pictures of the ray-traced view; the picture is the game's own", w, h);
        RtDestroyTargets();
        return false;
    }
    rtAdaptValid_ = false;
    rtSeenValid_ = false;
    rtBounceRefused_ = !(rtRelightWidePipe_ && rtBouncePipe_ && rtSettlePipe_ && rtSmoothPipe_ && rtJoinPipe_);
    rtAirRefused_ = !rtAirPipe_;
    return true;
}

// The pictures of the air (clouds, and the light the haze catches), made when first asked for:
// `divide` times smaller each way than the view. False when they are not to be had.
bool VulkanBackend::RtEnsureAir(int divide) {
    if (rtAirRefused_) return false;
    if (rtAirDivide_ > 0) return true;
    const VkImageUsageFlags target = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    const int w = (sw_ + divide - 1) / divide, h = (sh_ + divide - 1) / divide;
    bool ok = true;
    for (int i = 0; i < 2 && ok; ++i)
        ok = MakeImage(rtAirC_[i], w, h, VK_FORMAT_R16G16B16A16_SFLOAT, target) && MakeImage(rtAirH_[i], w, h, VK_FORMAT_R16G16B16A16_SFLOAT, target);
    if (!ok) {
        LOGE("vulkan: no graphics memory for the pictures of clouds and lit haze (%dx%d for the %dx%d view); the clouds and the haze are the game's own", w, h, sw_, sh_);
        RtDestroyAir();
        rtAirRefused_ = true;
        return false;
    }
    rtAirDivide_ = divide;
    rtAirValid_ = false;
    LOGI("vulkan: clouds and lit haze are worked out in a picture of %dx%d for the view's %dx%d", w, h, sw_, sh_);
    return true;
}

void VulkanBackend::RtDestroyAir() {
    for (Image* img : {&rtAirC_[0], &rtAirC_[1], &rtAirH_[0], &rtAirH_[1]}) DestroyImage(*img);
    rtAirDivide_ = 0;
    rtAirValid_ = false;
}

// Fills the clouds' pattern: with the pattern itself, or (while no frame has needed it) with
// nothing, so that the shaders that name it have something to be given.
bool VulkanBackend::RtFillNoise(bool pattern) {
    if (rtNoiseState_ == 2 || (rtNoiseState_ == 1 && !pattern)) return true;
    const VkImageSubresourceRange all = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    ToLayout(rtNoise_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    bool filled = false;
    if (pattern) {
        std::vector<uint8_t> texels;
        MakeCloudPattern(kNoiseSize, &texels);
        Slice up = Alloc(texels.size(), 4);
        if (up.data) {
            memcpy(up.data, texels.data(), texels.size());
            VkBufferImageCopy region = {};
            region.bufferOffset = up.offset;
            region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.imageExtent = {(uint32_t)kNoiseSize, (uint32_t)kNoiseSize, (uint32_t)kNoiseSize};
            vkCmdCopyBufferToImage(cmd_, up.buffer, rtNoise_.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
            filled = true;
        }
    }
    if (!filled) {
        const VkClearColorValue zero = {};
        vkCmdClearColorImage(cmd_, rtNoise_.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &zero, 1, &all);
    }
    ToLayout(rtNoise_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    rtNoiseState_ = filled ? 2 : 1;
    return filled || !pattern;
}

// The pictures that bounced light and reflections need, made when those are first asked for:
// what surface each pixel of the view shows, and the light's own pictures, `divide` times
// smaller each way than the view. False when they are not to be had.
bool VulkanBackend::RtEnsureBounce(int divide) {
    if (rtBounceRefused_) return false;
    if (rtBounceDivide_ > 0) return true;   // (as they were made: they stay until the view's pictures are made anew)
    const VkImageUsageFlags target = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    const VkFormat light = VK_FORMAT_R16G16B16A16_SFLOAT;
    const int w = (sw_ + divide - 1) / divide, h = (sh_ + divide - 1) / divide;
    bool ok = MakeImage(rtNormals_, sw_, sh_, light, target) && MakeImage(rtAlbedo_, sw_, sh_, VK_FORMAT_R8G8B8A8_SRGB, target) &&
              MakeImage(rtProps_, sw_, sh_, VK_FORMAT_R8G8B8A8_UNORM, target) && MakeImage(rtFull_, sw_, sh_, light, target) &&
              MakeImage(rtRawB_, w, h, light, target) && MakeImage(rtRawM_, w, h, light, target);
    for (int i = 0; i < 2 && ok; ++i) {
        ok = MakeImage(rtWasB_[i], w, h, light, target) && MakeImage(rtWasM_[i], w, h, light, target) && MakeImage(rtTmpB_[i], w, h, light, target) &&
             MakeImage(rtTmpM_[i], w, h, light, target);
    }
    if (!ok) {
        LOGE("vulkan: no graphics memory for the pictures of bounced light and reflections (%dx%d for the %dx%d view); the ray-traced picture is without them", w, h, sw_,
             sh_);
        RtDestroyBounce();
        rtBounceRefused_ = true;
        return false;
    }
    rtBounceDivide_ = divide;
    rtWasValid_ = false;
    LOGI("vulkan: bounced light and reflections are traced in a picture of %dx%d for the view's %dx%d", w, h, sw_, sh_);
    return true;
}

void VulkanBackend::RtDestroyBounce() {
    for (Image* img : {&rtNormals_, &rtAlbedo_, &rtProps_, &rtFull_, &rtRawB_, &rtRawM_, &rtWasB_[0], &rtWasB_[1], &rtWasM_[0], &rtWasM_[1], &rtTmpB_[0], &rtTmpB_[1],
                       &rtTmpM_[0], &rtTmpM_[1]})
        DestroyImage(*img);
    rtBounceDivide_ = 0;
    rtWasValid_ = false;
}

void VulkanBackend::RtDestroyTargets() {
    RtDestroyBounce();
    RtDestroyAir();
    DestroyImage(rtLight_);
    DestroyImage(rtDepth_);
    DestroyImage(rtSeen_[0]);
    DestroyImage(rtSeen_[1]);
    DestroyImage(rtMeter_);
    DestroyImage(rtAdapt_[0]);
    DestroyImage(rtAdapt_[1]);
}

// Where the game's frame lies in the 3D view's picture.
VkRect2D VulkanBackend::RtSceneRect() const {
    if (!boxed_) return VkRect2D{{0, 0}, {(uint32_t)sw_, (uint32_t)sh_}};
    return RectIn(box_.x * sw_, box_.y * sh_, (box_.x + box_.w) * sw_, (box_.y + box_.h) * sh_, sw_, sh_);
}

// ---- meshes ------------------------------------------------------------------------------------

void VulkanBackend::RtBeginFrame() {
    RtFrame& rf = rtFrames_[cur_];
    for (RtMesh& m : rf.dead) RtFreeMesh(m);
    rf.dead.clear();
    rf.scratchAt = 0;
    rf.scratchUsed = 0;
    rf.traced = false;
    rf.picUsed = 0;
}

// Working memory for one build, of the current command list's own.
VkDeviceAddress VulkanBackend::RtScratch(VkDeviceSize size) {
    RtFrame& rf = rtFrames_[cur_];
    for (;;) {
        if (rf.scratchAt < rf.scratch.size()) {
            RtBuffer& s = rf.scratch[rf.scratchAt];
            const VkDeviceSize at = AlignUp(s.address + rf.scratchUsed, rtScratchAlign_) - s.address;
            if (at + size <= s.size) {
                rf.scratchUsed = at + size;
                return s.address + at;
            }
            ++rf.scratchAt;
            rf.scratchUsed = 0;
            continue;
        }
        RtBuffer s;
        if (!RtBufferMake(s, std::max(kScratchBytes, size + rtScratchAlign_), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT, false)) return 0;
        rf.scratch.push_back(s);
    }
}

// Builds (or builds again, after its corners moved) the structure over one mesh's triangles.
bool VulkanBackend::RtBuildMesh(RtMesh& m, bool create) {
    VkAccelerationStructureGeometryKHR geo = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
    geo.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
    geo.flags = m.holes ? 0 : VK_GEOMETRY_OPAQUE_BIT_KHR;
    geo.geometry.triangles.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
    geo.geometry.triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
    geo.geometry.triangles.vertexData.deviceAddress = rtCorners_.address + (VkDeviceSize)m.firstTri * 3 * sizeof(RayCorner);
    geo.geometry.triangles.vertexStride = sizeof(RayCorner);
    geo.geometry.triangles.maxVertex = m.triCount * 3 - 1;
    geo.geometry.triangles.indexType = VK_INDEX_TYPE_NONE_KHR;
    VkAccelerationStructureBuildGeometryInfoKHR info = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
    info.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
    info.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
    info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    info.geometryCount = 1;
    info.pGeometries = &geo;
    VkAccelerationStructureBuildSizesInfoKHR sizes = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
    vkGetAccelerationStructureBuildSizesKHR(dev_, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &info, &m.triCount, &sizes);

    if (create) {
        const VkDeviceSize need = AlignUp(sizes.accelerationStructureSize, 256);
        uint64_t at = 0;
        int arena = -1;
        for (size_t i = 0; i < rtArenas_.size() && arena < 0; ++i)
            if (rtArenas_[i].ranges.Take(need, &at)) arena = (int)i;
        if (arena < 0) {
            RtArena a;
            if (!RtBufferMake(a.buffer, std::max(kArenaBytes, need), VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT, false))
                return false;
            a.ranges.Reset(a.buffer.size);
            a.ranges.Take(need, &at);
            rtArenas_.push_back(a);
            arena = (int)rtArenas_.size() - 1;
        }
        VkAccelerationStructureCreateInfoKHR ci = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR};
        ci.buffer = rtArenas_[arena].buffer.buffer;
        ci.offset = at;
        ci.size = sizes.accelerationStructureSize;
        ci.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
        if (vkCreateAccelerationStructureKHR(dev_, &ci, nullptr, &m.as) != VK_SUCCESS) {
            rtArenas_[arena].ranges.Give(at, need);
            m.as = VK_NULL_HANDLE;
            return false;
        }
        m.arena = arena;
        m.asOffset = at;
        m.asSize = need;
        VkAccelerationStructureDeviceAddressInfoKHR ad = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR};
        ad.accelerationStructure = m.as;
        m.address = vkGetAccelerationStructureDeviceAddressKHR(dev_, &ad);
        rtCounts_.structureBytes += need;
    }

    info.dstAccelerationStructure = m.as;
    info.scratchData.deviceAddress = RtScratch(sizes.buildScratchSize);
    if (!info.scratchData.deviceAddress) return false;
    VkAccelerationStructureBuildRangeInfoKHR range = {};
    range.primitiveCount = m.triCount;
    const VkAccelerationStructureBuildRangeInfoKHR* ranges = &range;
    EndPass();
    vkCmdBuildAccelerationStructuresKHR(cmd_, 1, &info, &ranges);
    return true;
}

void VulkanBackend::RtFreeMesh(RtMesh& m) {
    if (m.as) vkDestroyAccelerationStructureKHR(dev_, m.as, nullptr);
    if (m.arena >= 0 && m.arena < (int)rtArenas_.size()) {
        rtArenas_[m.arena].ranges.Give(m.asOffset, m.asSize);
        rtCounts_.structureBytes -= std::min<uint64_t>(rtCounts_.structureBytes, m.asSize);
    }
    if (m.triCount) rtTriRanges_.Give(m.firstTri, m.triCount);
    m = RtMesh();
}

uint32_t VulkanBackend::AddMesh(const RayCorner* corners, const RayTriangle* tris, uint32_t triCount, bool holes) {
    if (!rtOn_ || triCount == 0 || triCount > (1u << 22)) return 0;
    uint64_t first = 0;
    if (!rtTriRanges_.Take(triCount, &first)) {
        // more room: new blocks twice the size, what there is copied over. Nothing recorded or
        // running may still read the old ones when they go.
        uint32_t capacity = rtTriCapacity_;
        while (capacity - rtTriCapacity_ < triCount) capacity *= 2;
        if (capacity > (1u << 24)) return 0;   // a hit triangle's number has to fit in 24 bits
        RtBuffer corners2, tris2;
        const VkBufferUsageFlags geometry = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
                                            VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
        if (!RtBufferMake(corners2, (VkDeviceSize)capacity * 3 * sizeof(RayCorner), geometry, true) ||
            !RtBufferMake(tris2, (VkDeviceSize)capacity * sizeof(RayTriangle), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true)) {
            RtBufferFree(corners2);
            RtBufferFree(tris2);
            return 0;
        }
        Flush();
        Drain();
        memcpy(corners2.data, rtCorners_.data, (size_t)rtCorners_.size);
        memcpy(tris2.data, rtTris_.data, (size_t)rtTris_.size);
        RtBufferFree(rtCorners_);
        RtBufferFree(rtTris_);
        rtCorners_ = corners2;
        rtTris_ = tris2;
        rtTriRanges_.Give(rtTriCapacity_, capacity - rtTriCapacity_);
        LOGI("vulkan: room for the ray-traced scene's triangles raised from %u to %u", rtTriCapacity_, capacity);
        rtTriCapacity_ = capacity;
        if (!rtTriRanges_.Take(triCount, &first)) return 0;
    }
    memcpy(rtCorners_.data + first * 3 * sizeof(RayCorner), corners, (size_t)triCount * 3 * sizeof(RayCorner));
    memcpy(rtTris_.data + first * sizeof(RayTriangle), tris, (size_t)triCount * sizeof(RayTriangle));

    uint32_t id = 0;
    for (uint32_t i = 1; i < rtMeshes_.size() && !id; ++i)
        if (!rtMeshes_[i].used) id = i;
    if (!id) {
        rtMeshes_.push_back(RtMesh());
        id = (uint32_t)rtMeshes_.size() - 1;
    }
    RtMesh m;
    m.used = true;
    m.holes = holes;
    m.firstTri = (uint32_t)first;
    m.triCount = triCount;
    if (!RtBuildMesh(m, true)) {
        if (rtWarnings_++ < 4) LOGE("vulkan: a mesh of %u triangles could not be prepared for ray tracing", triCount);
        rtTriRanges_.Give(first, triCount);
        return 0;
    }
    rtMeshes_[id] = m;
    ++rtCounts_.meshes;
    rtCounts_.triangles += triCount;
    return id;
}

bool VulkanBackend::UpdateMesh(uint32_t mesh, const RayCorner* corners, const RayTriangle* tris, uint32_t triCount) {
    if (!rtOn_ || mesh == 0 || mesh >= rtMeshes_.size() || !rtMeshes_[mesh].used || rtMeshes_[mesh].triCount != triCount) return false;
    RtMesh& m = rtMeshes_[mesh];
    // the frame before may still be drawn from these corners
    WaitFrame(frames_[cur_ ^ 1]);
    memcpy(rtCorners_.data + (size_t)m.firstTri * 3 * sizeof(RayCorner), corners, (size_t)triCount * 3 * sizeof(RayCorner));
    memcpy(rtTris_.data + (size_t)m.firstTri * sizeof(RayTriangle), tris, (size_t)triCount * sizeof(RayTriangle));
    return RtBuildMesh(m, false);
}

void VulkanBackend::SetTriangleSkin(uint32_t mesh, uint32_t tri, uint32_t skin) {
    if (!rtOn_ || mesh == 0 || mesh >= rtMeshes_.size() || !rtMeshes_[mesh].used || tri >= rtMeshes_[mesh].triCount) return;
    RayTriangle* t = (RayTriangle*)(rtTris_.data + ((size_t)rtMeshes_[mesh].firstTri + tri) * sizeof(RayTriangle));
    t->skin = skin;
}

void VulkanBackend::SetSkins(const RaySkin* skins, uint32_t count) {
    if (!rtOn_) return;
    rtSkinCount_ = std::min(count, kMaxSkins);
    memcpy(rtSkins_.data, skins, (size_t)rtSkinCount_ * sizeof(RaySkin));
}

void VulkanBackend::RemoveMesh(uint32_t mesh) {
    if (!rtOn_ || mesh == 0 || mesh >= rtMeshes_.size() || !rtMeshes_[mesh].used) return;
    // frames recorded or running may still trace it: it goes when this command list is next started over
    rtFrames_[cur_].dead.push_back(rtMeshes_[mesh]);
    --rtCounts_.meshes;
    rtCounts_.triangles -= rtMeshes_[mesh].triCount;
    rtMeshes_[mesh] = RtMesh();
}

void VulkanBackend::SetMaterials(const RayMaterial* materials, uint32_t count) {
    if (!rtOn_) return;
    memcpy(rtMaterials_.data, materials, (size_t)std::min(count, kMaxMaterials) * sizeof(RayMaterial));
}

// ---- a frame --------------------------------------------------------------------------------------

// The structure over everything placed in this frame.
bool VulkanBackend::RtBuildTop(RtFrame& rf, const RayInstance* instances, uint32_t count) {
    const uint32_t room = std::max(count, 1u);
    if (rf.instanceCapacity < room) {
        RtBufferFree(rf.instances);
        rf.instanceCapacity = 0;
        const uint32_t capacity = std::max(room + room / 2, 512u);
        if (!RtBufferMake(rf.instances, (VkDeviceSize)capacity * sizeof(VkAccelerationStructureInstanceKHR),
                          VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR, true))
            return false;
        rf.instanceCapacity = capacity;
    }
    VkAccelerationStructureInstanceKHR* out = (VkAccelerationStructureInstanceKHR*)rf.instances.data;
    uint32_t n = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const RayInstance& in = instances[i];
        if (in.mesh == 0 || in.mesh >= rtMeshes_.size() || !rtMeshes_[in.mesh].used) continue;
        const RtMesh& m = rtMeshes_[in.mesh];
        VkAccelerationStructureInstanceKHR& o = out[n++];
        memset(&o, 0, sizeof(o));
        memcpy(o.transform.matrix, in.m, sizeof(float) * 12);
        o.instanceCustomIndex = m.firstTri & 0xFFFFFF;   // the shader adds the triangle's number within the mesh
        o.mask = in.mask & 0xFF;
        // (no table of shaders is used, so this field is free: the shader reads it back as a mark)
        o.instanceShaderBindingTableRecordOffset = (in.mask & kRayCabin) ? 1 : 0;
        o.accelerationStructureReference = m.address;
    }

    VkAccelerationStructureGeometryKHR geo = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
    geo.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
    geo.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
    geo.geometry.instances.data.deviceAddress = rf.instances.address;
    VkAccelerationStructureBuildGeometryInfoKHR info = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
    info.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
    info.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
    info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    info.geometryCount = 1;
    info.pGeometries = &geo;
    VkAccelerationStructureBuildSizesInfoKHR sizes = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
    const uint32_t sizedFor = rf.instanceCapacity;
    vkGetAccelerationStructureBuildSizesKHR(dev_, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &info, &sizedFor, &sizes);
    if (!rf.tlas || rf.top.size < sizes.accelerationStructureSize) {
        if (rf.tlas) vkDestroyAccelerationStructureKHR(dev_, rf.tlas, nullptr);
        rf.tlas = VK_NULL_HANDLE;
        RtBufferFree(rf.top);
        if (!RtBufferMake(rf.top, sizes.accelerationStructureSize, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT, false))
            return false;
        VkAccelerationStructureCreateInfoKHR ci = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR};
        ci.buffer = rf.top.buffer;
        ci.size = sizes.accelerationStructureSize;
        ci.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
        if (vkCreateAccelerationStructureKHR(dev_, &ci, nullptr, &rf.tlas) != VK_SUCCESS) {
            rf.tlas = VK_NULL_HANDLE;
            return false;
        }
    }
    info.dstAccelerationStructure = rf.tlas;
    info.scratchData.deviceAddress = RtScratch(sizes.buildScratchSize);
    if (!info.scratchData.deviceAddress) return false;
    VkAccelerationStructureBuildRangeInfoKHR range = {};
    range.primitiveCount = n;
    const VkAccelerationStructureBuildRangeInfoKHR* ranges = &range;

    // the meshes' structures built earlier in this list have to be finished before this one reads them
    VkMemoryBarrier before = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    before.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
    before.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
    vkCmdPipelineBarrier(cmd_, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, 0, 1, &before, 0, nullptr, 0,
                         nullptr);
    vkCmdBuildAccelerationStructuresKHR(cmd_, 1, &info, &ranges);
    // ... and this one before the rays
    VkMemoryBarrier after = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    after.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
    after.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR;
    vkCmdPipelineBarrier(cmd_, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 1, &after, 0, nullptr, 0, nullptr);
    rtCounts_.instances = n;
    return true;
}

// The lights and the grid the shader finds them by: the space around them cut into cells, each
// with the list of lights that reach into it. In the block: first the lights, then the grid
// (for each cell where its list starts and how long it is, then the lists).
bool VulkanBackend::RtWriteLights(RtFrame& rf, const RayLight* lights, uint32_t count, float gridMin[4], int gridDims[4], VkDeviceSize* gridOffset,
                                  VkDeviceSize* gridBytes) {
    std::vector<uint32_t> grid;
    gridMin[0] = gridMin[1] = gridMin[2] = 0.0f;
    gridMin[3] = 1.0f;
    gridDims[0] = gridDims[1] = gridDims[2] = 1;
    gridDims[3] = (int)count;
    if (count > 0) {
        float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
        for (uint32_t i = 0; i < count; ++i) {
            for (int k = 0; k < 3; ++k) {
                lo[k] = std::min(lo[k], lights[i].pos[k] - lights[i].range);
                hi[k] = std::max(hi[k], lights[i].pos[k] + lights[i].range);
            }
        }
        const float cell = std::max({(hi[0] - lo[0]) / kGridCells, (hi[1] - lo[1]) / kGridCellsUp, (hi[2] - lo[2]) / kGridCells, 1.0f});
        int dims[3];
        for (int k = 0; k < 3; ++k) dims[k] = std::clamp((int)std::ceil((hi[k] - lo[k]) / cell), 1, k == 1 ? kGridCellsUp : kGridCells);
        const size_t cells = (size_t)dims[0] * dims[1] * dims[2];
        auto span = [&](const RayLight& l, int k, int* a, int* b) {
            *a = std::clamp((int)std::floor((l.pos[k] - l.range - lo[k]) / cell), 0, dims[k] - 1);
            *b = std::clamp((int)std::floor((l.pos[k] + l.range - lo[k]) / cell), 0, dims[k] - 1);
        };
        std::vector<uint32_t> counts(cells, 0);
        size_t entries = 0;
        for (uint32_t i = 0; i < count; ++i) {
            int a[3], b[3];
            for (int k = 0; k < 3; ++k) span(lights[i], k, &a[k], &b[k]);
            for (int z = a[2]; z <= b[2]; ++z)
                for (int y = a[1]; y <= b[1]; ++y)
                    for (int x = a[0]; x <= b[0]; ++x) {
                        ++counts[(size_t)x + (size_t)dims[0] * ((size_t)y + (size_t)dims[1] * z)];
                        ++entries;
                    }
        }
        if (entries > kMaxGridEntries) {
            if (rtWarnings_++ < 4) LOGI("vulkan: %u lights reach into too many places at once (%zu); the lights are left out of this frame", count, entries);
            gridDims[3] = 0;
        } else {
            grid.assign(cells * 2 + entries, 0);
            uint32_t at = (uint32_t)(cells * 2);
            for (size_t c = 0; c < cells; ++c) {
                grid[c * 2] = at;
                at += counts[c];
            }
            for (uint32_t i = 0; i < count; ++i) {
                int a[3], b[3];
                for (int k = 0; k < 3; ++k) span(lights[i], k, &a[k], &b[k]);
                for (int z = a[2]; z <= b[2]; ++z)
                    for (int y = a[1]; y <= b[1]; ++y)
                        for (int x = a[0]; x <= b[0]; ++x) {
                            const size_t c = (size_t)x + (size_t)dims[0] * ((size_t)y + (size_t)dims[1] * z);
                            grid[grid[c * 2] + grid[c * 2 + 1]++] = i;
                        }
            }
            memcpy(gridMin, lo, sizeof(lo));
            gridMin[3] = cell;
            memcpy(gridDims, dims, sizeof(dims));
        }
    }
    if (grid.empty()) grid.assign(4, 0);

    const VkDeviceSize lightBytes = AlignUp(std::max<VkDeviceSize>((VkDeviceSize)count * sizeof(RayLight), sizeof(RayLight)), 256);
    const VkDeviceSize need = lightBytes + grid.size() * sizeof(uint32_t);
    if (rf.lights.size < need) {
        RtBufferFree(rf.lights);
        if (!RtBufferMake(rf.lights, AlignUp(need + need / 2, 4096), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true)) return false;
    }
    memset(rf.lights.data, 0, sizeof(RayLight));
    if (count) memcpy(rf.lights.data, lights, (size_t)count * sizeof(RayLight));
    memcpy(rf.lights.data + lightBytes, grid.data(), grid.size() * sizeof(uint32_t));
    *gridOffset = lightBytes;
    *gridBytes = grid.size() * sizeof(uint32_t);
    rtCounts_.lights = count;
    return true;
}

// One of the steps that draw over whole pictures: into `to` (all of one size), inside `area`.
void VulkanBackend::RtPass(VkPipeline pipe, VkPipelineLayout layout, VkDescriptorSet set, Image* const* to, int toCount, const VkRect2D& area) {
    for (int i = 0; i < toCount; ++i) ToLayout(*to[i], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    VkRenderingAttachmentInfo att[8] = {};
    for (int i = 0; i < toCount; ++i) {
        att[i].sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
        att[i].imageView = to[i]->view;
        att[i].imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        att[i].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        att[i].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    }
    VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO};
    ri.renderArea = {{0, 0}, {(uint32_t)to[0]->w, (uint32_t)to[0]->h}};
    ri.layerCount = 1;
    ri.colorAttachmentCount = (uint32_t)toCount;
    ri.pColorAttachments = att;
    vkCmdBeginRendering(cmd_, &ri);
    vkCmdBindPipeline(cmd_, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    vkCmdBindDescriptorSets(cmd_, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &set, 0, nullptr);
    const VkViewport vp = {0.0f, 0.0f, (float)to[0]->w, (float)to[0]->h, 0.0f, 1.0f};
    vkCmdSetViewport(cmd_, 0, 1, &vp);
    vkCmdSetScissor(cmd_, 0, 1, &area);
    vkCmdDraw(cmd_, 3, 1, 0, 0);
    vkCmdEndRendering(cmd_);
    boundPipeline_ = VK_NULL_HANDLE;
    boundSet_ = VK_NULL_HANDLE;
    haveApplied_ = false;
    viewportSet_ = false;
}

// What a step that reads pictures only is given: the frame's numbers and the pictures in `from`.
// Null when there is none left for this frame.
VkDescriptorSet VulkanBackend::RtPicSet(const void* constants, size_t constantsBytes, Image* const* from, int fromCount) {
    RtFrame& rf = rtFrames_[cur_];
    if (rf.picUsed >= kPicSets || fromCount > (int)kPicImages) return VK_NULL_HANDLE;
    Slice c = Alloc(AlignUp(constantsBytes, kConstantsBytes), kConstantsBytes);
    if (!c.data) return VK_NULL_HANDLE;
    memcpy(c.data, constants, constantsBytes);
    const VkDescriptorSet set = rf.picSets[rf.picUsed++];
    const VkDescriptorBufferInfo buffer = {c.buffer, c.offset, constantsBytes};
    VkDescriptorImageInfo images[kPicImages] = {};
    VkWriteDescriptorSet w[1 + kPicImages] = {};
    for (uint32_t i = 0; i < 1 + kPicImages; ++i) {
        w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        w[i].dstSet = set;
        w[i].dstBinding = i;
        w[i].descriptorCount = 1;
        w[i].descriptorType = i == 0 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        if (i == 0) {
            w[i].pBufferInfo = &buffer;
            continue;
        }
        const int k = (int)i - 1;
        if (k < fromCount) ToLayout(*from[k], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        images[k].imageView = k < fromCount ? from[k]->view : dummy_.view;
        images[k].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        w[i].pImageInfo = &images[k];
    }
    vkUpdateDescriptorSets(dev_, 1 + kPicImages, w, 0, nullptr);
    return set;
}

bool VulkanBackend::RtPicPass(VkPipeline pipe, const void* constants, size_t constantsBytes, Image* const* from, int fromCount, Image* const* to, int toCount,
                              const VkRect2D& area) {
    if (!pipe) return false;
    const VkDescriptorSet set = RtPicSet(constants, constantsBytes, from, fromCount);
    if (!set) return false;
    RtPass(pipe, rtPicLayout_, set, to, toCount, area);
    return true;
}

bool VulkanBackend::Trace(const RayFrame& frame, const RayInstance* instances, uint32_t instanceCount, const RayLight* lights, uint32_t lightCount) {
    if (!rtOn_ || !color_.image || !rtLight_.image) return false;
    RtFrame& rf = rtFrames_[cur_];
    if (rf.traced) return false;
    Flush();   // what the game drew before this point goes first
    EndPass();
    Mark("the game's drawing before it");

    float gridMin[4];
    int gridDims[4];
    VkDeviceSize gridOffset = 0, gridBytes = 0;
    if (!RtBuildTop(rf, instances, instanceCount) || !RtWriteLights(rf, lights, lightCount, gridMin, gridDims, &gridOffset, &gridBytes)) {
        if (rtWarnings_++ < 4) LOGE("vulkan: the ray-traced scene could not be set up for a frame; it is drawn as the game draws it");
        return false;
    }
    rf.traced = true;
    frames_[cur_].marksTraced = true;
    Mark("the scene for the rays");

    // Bounced light and reflections: in the picture itself and in the views of it that show them.
    const bool shows = frame.show == kRayPicture || frame.show == kRayLightOnly || frame.show >= kRayBounced;
    const bool mirrors = frame.show == kRayMirrors;   // that view is of reflections alone, on every surface
    bool bounced = shows && (frame.bounceRays > 0 || frame.mirrorRays > 0 || mirrors);
    if (bounced) {
        // (their picture is measured against the screen's: a view drawn larger than it is shown does not make it larger)
        const int divide = std::clamp((int)std::lround(std::max(frame.bounceDivide, 1) * (double)sw_ / std::max(rw_, 1)), 1, 4);
        bounced = RtEnsureBounce(divide);
    }
    const bool bouncedLight = bounced && frame.bounceRays > 0 && !mirrors, mirroredLight = bounced && (frame.mirrorRays > 0 || mirrors);

    // The air: clouds as a volume (which also shade the ground) and haze that catches light.
    // Their own step runs for the picture itself and for the views of them alone.
    bool airOk = frame.cloudSteps > 0 || frame.hazeSteps > 0;
    if (airOk) {
        const int divide = std::clamp((int)std::lround(std::max(frame.airDivide, 1) * (double)sw_ / std::max(rw_, 1)), 1, 4);
        airOk = RtEnsureAir(divide);
    }
    const bool clouds = airOk && frame.cloudSteps > 0 && RtFillNoise(true);
    if (!clouds) RtFillNoise(false);
    const bool litHaze = airOk && frame.hazeSteps > 0;
    const bool airPass = (clouds || litHaze) && (frame.show == kRayPicture || frame.show == kRayClouds || frame.show == kRayHaze);
    rtCounts_.cloudsDrawn = clouds;
    const int airBefore = rtAirCur_;
    if (airPass) rtAirCur_ ^= 1;

    // The rays asked for are for a pixel of the screen. A view drawn larger than it is shown
    // (supersampling) has several pixels to each of the screen's, which are averaged when it is
    // scaled down: each of them sends its share of the rays, so that the picture is smoothed as
    // before and costs no more rays than the screen has pixels for.
    const double perScreen = std::max(1.0, (double)sw_ * sh_ / std::max(1.0, (double)rw_ * rh_));
    const int askedPixelRays = std::clamp(frame.pixelRays, 1, 4);
    const int pixelRays = std::clamp((int)std::ceil(askedPixelRays / perScreen - 0.01), 1, 4);
    const auto share = [&](int rays) {
        return rays <= 0 ? 0 : std::clamp((int)std::ceil(std::min(rays, 16) * (double)askedPixelRays / (perScreen * pixelRays) - 0.01), 1, 16);
    };
    const int sunRays = share(frame.sunRays), skyRays = share(frame.skyRays);
    if (!rtSharesSaid_ && perScreen > 1.01) {
        rtSharesSaid_ = true;
        LOGI("vulkan: the view has %.2f pixels to each of the screen's: each sends %d ray(s), %d toward the sun, %d into the sky", perScreen, pixelRays, sunRays, skyRays);
    }

    const VkRect2D rect = RtSceneRect();
    RayCB cb = {};
    memcpy(cb.camRight, frame.right, 12);
    cb.camRight[3] = frame.scaleX;
    memcpy(cb.camUp, frame.up, 12);
    cb.camUp[3] = frame.scaleY;
    memcpy(cb.camForward, frame.forward, 12);
    cb.camForward[3] = frame.nearZ;
    cb.centre[0] = frame.centreX;
    cb.centre[1] = frame.centreY;
    cb.centre[2] = frame.farZ;
    cb.centre[3] = frame.depthBias;
    cb.viewport[0] = (float)rect.offset.x;
    cb.viewport[1] = (float)rect.offset.y;
    cb.viewport[2] = (float)rect.extent.width;
    cb.viewport[3] = (float)rect.extent.height;
    cb.frame[0] = (float)fw_;
    cb.frame[1] = (float)fh_;
    cb.frame[2] = frame.depthScale;
    cb.frame[3] = (float)pixelRays;
    memcpy(cb.sunDir, frame.sunDir, 12);
    cb.sunDir[3] = frame.sunSize;
    memcpy(cb.sunColour, frame.sunColour, 12);
    cb.sunColour[3] = (float)sunRays;
    for (int i = 0; i < 3; ++i) cb.skyColour[i] = frame.skyColour[i] * (bouncedLight ? frame.bounceSky : 1.0f);
    cb.skyColour[3] = (float)skyRays;
    cb.skyReach[0] = frame.skyReach;
    cb.skyReach[1] = frame.skyBelow;
    cb.skyReach[3] = bouncedLight ? frame.bounceFill : frame.skyFill;
    cb.skyReach[2] = (float)rtSkinCount_;
    memcpy(cb.ambient, frame.ambient, 12);
    cb.ambient[3] = frame.glowStrength;
    memcpy(cb.cabin, frame.cabinLight, 12);
    cb.cabin[3] = mirroredLight ? 0.0f : 0.5f;   // without reflections a metal is given half the sky's light as if it were dull
    const int seenBefore = rtSeenCur_;
    rtSeenCur_ ^= 1;
    memcpy(cb.prevRight, frame.prevRight, 12);
    cb.prevRight[3] = frame.prevScaleX;
    memcpy(cb.prevUp, frame.prevUp, 12);
    cb.prevUp[3] = frame.prevScaleY;
    memcpy(cb.prevForward, frame.prevForward, 12);
    cb.prevForward[3] = sunRays == 1 && frame.sunRays > 1 ? 1.0f : 0.0f;
    memcpy(cb.prevMoved, frame.moved, 12);
    cb.prevMoved[3] = frame.history && rtSeenValid_ ? 1.0f : 0.0f;
    memcpy(cb.gridMin, gridMin, sizeof(gridMin));
    memcpy(cb.gridDims, gridDims, sizeof(gridDims));
    cb.mode[0] = frame.show;
    cb.mode[1] = (int32_t)frame.number;
    cb.mode[2] = (int32_t)std::min<size_t>(textures_.size() + 1, kRayTextures);
    cb.mode[3] = frame.flipFront ? 1 : 0;
    cb.bounce[0] = (float)std::max(rtBounceDivide_, 1);
    cb.bounce[1] = bouncedLight ? (float)std::clamp(frame.bounceRays, 1, 4) : 0.0f;
    cb.bounce[2] = mirroredLight ? 1.0f : 0.0f;
    cb.bounce[3] = frame.bounceStrength;
    cb.haze[0] = frame.fogStart;
    cb.haze[1] = frame.fogEnd;
    cb.haze[2] = frame.outdoors ? 1.0f : 0.0f;
    cb.haze[3] = frame.bounceReach;
    memcpy(cb.skyShown, cb.skyColour, 12);
    cb.skyShown[3] = frame.lampGlow;
    cb.smooth[0] = 1.0f;
    cb.smooth[1] = kSettleBounced;
    cb.smooth[2] = kSettleMirrored;
    {
        // the most light one bounced ray may bring back: a few times what the brightest lit wall sends on
        const auto brightness = [](const float* c) { return std::max(c[0], std::max(c[1], c[2])); };
        cb.smooth[3] = 3.0f * (brightness(frame.sunColour) + brightness(cb.skyColour)) + 1.0f;
    }
    cb.cloud[0] = frame.cloudBase;
    cb.cloud[1] = frame.cloudTop;
    cb.cloud[2] = clouds ? frame.cloudCover : 0.0f;
    cb.cloud[3] = frame.cloudDim;
    memcpy(cb.cloudAt, frame.cloudAt, 12);
    cb.cloudAt[3] = std::max(frame.cloudPattern, 1.0f);
    memcpy(cb.cloudSun, frame.cloudSun, 12);
    cb.cloudSun[3] = airPass && clouds ? (float)std::clamp(frame.cloudSteps, 1, 128) : 0.0f;
    memcpy(cb.cloudSky, frame.cloudSky, 12);
    cb.cloudSky[3] = (float)std::clamp(frame.cloudSunSteps, 1, 8);
    cb.air[0] = (float)std::max(rtAirDivide_, 1);
    cb.air[1] = airPass && litHaze ? (float)std::clamp(frame.hazeSteps, 1, 64) : 0.0f;
    cb.air[2] = frame.hazeCatch;
    cb.air[3] = frame.hazeReach;
    memcpy(cb.airSun, frame.hazeSun, 12);
    cb.airSun[3] = frame.lampHalo;
    memcpy(cb.fogShown, frame.fogColour, 12);
    cb.fogShown[3] = frame.exposure;
    cb.airWas[0] = airPass && frame.history && rtAirValid_ ? 1.0f : 0.0f;
    cb.airWas[1] = kSettleAir;
    cb.airWas[2] = frame.cloudShade;
    cb.airWas[3] = std::max(frame.lampReach, 0.1f);
    // how far the pattern has moved against the eye since the frame before (the clouds drift, the
    // eye moves): the shortest way round, as the pattern repeats
    for (int i = 0; i < 3; ++i) {
        const float size = cb.cloudAt[3];
        float moved = frame.cloudAt[i] - rtCloudAtWas_[i];
        moved -= size * std::floor(moved / size + 0.5f);
        cb.cloudWas[i] = cb.airWas[0] > 0.0f && clouds ? moved : 0.0f;
        rtCloudAtWas_[i] = frame.cloudAt[i];
    }
    cb.cloudWas[3] = std::max(frame.lampNear, 1.0f);
    Slice constants = Alloc(AlignUp(sizeof(cb), kConstantsBytes), kConstantsBytes);
    if (!constants.data) return false;
    memcpy(constants.data, &cb, sizeof(cb));

    // what the shaders that trace rays read
    {
        std::vector<VkDescriptorImageInfo> images(kRayTextures);
        for (uint32_t i = 0; i < kRayTextures; ++i) {
            images[i].imageView = dummy_.view;
            images[i].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            if (i >= 1 && i <= textures_.size()) {
                const Tex& t = textures_[i - 1];
                if (t.used && t.filled && t.img.layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) images[i].imageView = t.img.view;
            }
        }
        VkDescriptorImageInfo samplerInfo = {};
        samplerInfo.sampler = rtSampler_;
        const VkDescriptorBufferInfo buffers[7] = {{constants.buffer, constants.offset, sizeof(RayCB)},
                                                   {rtCorners_.buffer, 0, VK_WHOLE_SIZE},
                                                   {rtTris_.buffer, 0, VK_WHOLE_SIZE},
                                                   {rtMaterials_.buffer, 0, VK_WHOLE_SIZE},
                                                   {rf.lights.buffer, 0, gridOffset},
                                                   {rf.lights.buffer, gridOffset, gridBytes},
                                                   {rtSkins_.buffer, 0, VK_WHOLE_SIZE}};
        VkWriteDescriptorSetAccelerationStructureKHR top = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR};
        top.accelerationStructureCount = 1;
        top.pAccelerationStructures = &rf.tlas;
        // the frame before's, and (for the bounce step) what this frame's first step wrote about each pixel's surface
        // and the exposure's picture, for how bright the view was
        // and the clouds' pattern, and the air's own pictures of the frame before
        VkDescriptorImageInfo pictures[9] = {};
        const VkImageView surface[9] = {rtSeen_[seenBefore].view, rtDepth_.view, rtNormals_.view, rtAlbedo_.view, rtProps_.view, rtAdapt_[rtAdaptCur_].view,
                                        rtNoise_.view, rtAirC_[airBefore].view, rtAirH_[airBefore].view};
        for (int i = 0; i < 9; ++i) {
            pictures[i].imageView = i < 2 || i == 5 || i == 6 || (i >= 7 ? airPass : bounced) ? surface[i] : dummy_.view;
            pictures[i].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        }
        VkWriteDescriptorSet w[kRayBindings] = {};
        for (uint32_t i = 0; i < kRayBindings; ++i) {
            w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            w[i].dstSet = rf.set;
            w[i].dstBinding = i;
            w[i].descriptorCount = 1;
        }
        w[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        w[0].pBufferInfo = &buffers[0];
        w[1].descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
        w[1].pNext = &top;
        for (uint32_t i = 2; i <= 6; ++i) {
            w[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            w[i].pBufferInfo = &buffers[i - 1];
        }
        w[7].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
        w[7].pImageInfo = &samplerInfo;
        w[8].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        w[8].descriptorCount = kRayTextures;
        w[8].pImageInfo = images.data();
        w[9].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        w[9].pBufferInfo = &buffers[6];
        for (uint32_t i = 10; i < kRayBindings; ++i) {
            w[i].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
            w[i].pImageInfo = &pictures[i - 10];
        }
        vkUpdateDescriptorSets(dev_, kRayBindings, w, 0, nullptr);
    }

    // relight: light and depth for every pixel of the view, and what surface it shows
    ToLayout(rtSeen_[seenBefore], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    if (!rtAdaptValid_) {
        // (before the first frame has been measured: an exposure of 1, and a view with no light in it)
        const float first[4] = {1.0f, 0.0f, 0.0f, 1.0f};
        ClearColor(rtAdapt_[0], first, nullptr, 0);
        ClearColor(rtAdapt_[1], first, nullptr, 0);
    }
    ToLayout(rtAdapt_[rtAdaptCur_], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    {
        Image* to[6] = {&rtLight_, &rtDepth_, &rtSeen_[rtSeenCur_], &rtNormals_, &rtAlbedo_, &rtProps_};
        const int count = bounced ? 6 : 3;
        for (int i = 0; i < count; ++i) ToLayout(*to[i], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        VkRenderingAttachmentInfo att[6] = {};
        for (int i = 0; i < count; ++i) {
            att[i].sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
            att[i].imageView = to[i]->view;
            att[i].imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            att[i].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            att[i].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        }
        att[1].clearValue.color.float32[0] = 1.0f;
        VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO};
        ri.renderArea = {{0, 0}, {(uint32_t)sw_, (uint32_t)sh_}};
        ri.layerCount = 1;
        ri.colorAttachmentCount = (uint32_t)count;
        ri.pColorAttachments = att;
        vkCmdBeginRendering(cmd_, &ri);
        vkCmdBindPipeline(cmd_, VK_PIPELINE_BIND_POINT_GRAPHICS, bounced ? rtRelightWidePipe_ : rtRelightPipe_);
        vkCmdBindDescriptorSets(cmd_, VK_PIPELINE_BIND_POINT_GRAPHICS, rtLayout_, 0, 1, &rf.set, 0, nullptr);
        const VkViewport vp = {0.0f, 0.0f, (float)sw_, (float)sh_, 0.0f, 1.0f};
        vkCmdSetViewport(cmd_, 0, 1, &vp);
        vkCmdSetScissor(cmd_, 0, 1, &rect);
        vkCmdDraw(cmd_, 3, 1, 0, 0);
        vkCmdEndRendering(cmd_);
        rtSeenValid_ = true;
    }
    Mark("direct light");
    boundPipeline_ = VK_NULL_HANDLE;
    boundSet_ = VK_NULL_HANDLE;
    haveApplied_ = false;
    viewportSet_ = false;

    // bounced light and reflections: traced, settled over time, smoothed, and joined to the rest
    Image* lit = &rtLight_;
    if (bounced) {
        const int d = rtBounceDivide_;
        const int x0 = rect.offset.x / d, y0 = rect.offset.y / d;
        const int x1 = (rect.offset.x + (int)rect.extent.width + d - 1) / d, y1 = (rect.offset.y + (int)rect.extent.height + d - 1) / d;
        const VkRect2D area = {{x0, y0}, {(uint32_t)(x1 - x0), (uint32_t)(y1 - y0)}};
        for (Image* img : {&rtDepth_, &rtNormals_, &rtAlbedo_, &rtProps_}) ToLayout(*img, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        Image* raw[2] = {&rtRawB_, &rtRawM_};
        RtPass(rtBouncePipe_, rtLayout_, rf.set, raw, 2, area);
        Mark("bounced light and reflections");

        const int was = rtWasCur_;
        rtWasCur_ ^= 1;
        RayCB pc = cb;
        if (!rtWasValid_) pc.prevMoved[3] = 0.0f;
        Image* settleFrom[7] = {&rtRawB_, &rtRawM_, &rtWasB_[was], &rtWasM_[was], &rtDepth_, &rtProps_, &rtSeen_[seenBefore]};
        Image* settled[2] = {&rtWasB_[rtWasCur_], &rtWasM_[rtWasCur_]};
        bool ok = RtPicPass(rtSettlePipe_, &pc, sizeof(pc), settleFrom, 7, settled, 2, area);
        rtWasValid_ = ok;

        Image* b = settled[0];
        Image* m = settled[1];
        for (int i = 0; ok && i < std::clamp(frame.smoothPasses, 0, 5); ++i) {
            pc.smooth[0] = (float)(1 << i);
            Image* from[5] = {b, m, &rtDepth_, &rtNormals_, &rtProps_};
            Image* to[2] = {&rtTmpB_[i & 1], &rtTmpM_[i & 1]};
            if (!RtPicPass(rtSmoothPipe_, &pc, sizeof(pc), from, 5, to, 2, area)) break;
            b = to[0];
            m = to[1];
        }
        if (frame.show == kRayBouncedRaw || frame.show == kRayMirroredRaw) {   // as the rays found them
            b = &rtRawB_;
            m = &rtRawM_;
        }
        Image* joinFrom[7] = {&rtLight_, b, m, &rtDepth_, &rtNormals_, &rtAlbedo_, &rtProps_};
        Image* joined[1] = {&rtFull_};
        if (ok && RtPicPass(rtJoinPipe_, &cb, sizeof(cb), joinFrom, 7, joined, 1, rect)) lit = &rtFull_;
        Mark("settling and smoothing them");
    }

    // the air: clouds and the light the haze catches, along each pixel's ray, settled over time
    if (airPass) {
        const int d = rtAirDivide_;
        const int x0 = rect.offset.x / d, y0 = rect.offset.y / d;
        const int x1 = (rect.offset.x + (int)rect.extent.width + d - 1) / d, y1 = (rect.offset.y + (int)rect.extent.height + d - 1) / d;
        const VkRect2D area = {{x0, y0}, {(uint32_t)(x1 - x0), (uint32_t)(y1 - y0)}};
        for (Image* img : {&rtDepth_, &rtAirC_[airBefore], &rtAirH_[airBefore]}) ToLayout(*img, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        Image* to[2] = {&rtAirC_[rtAirCur_], &rtAirH_[rtAirCur_]};
        RtPass(rtAirPipe_, rtLayout_, rf.set, to, 2, area);
        rtAirValid_ = true;
        Mark("clouds and haze");
    } else {
        rtAirValid_ = false;
    }

    // meter: how bright the view is, and the exposure that follows it a step at a time
    {
        MeterCB mc = {};
        mc.rect[0] = (float)rect.offset.x / sw_;
        mc.rect[1] = (float)rect.offset.y / sh_;
        mc.rect[2] = (float)(rect.offset.x + rect.extent.width) / sw_;
        mc.rect[3] = (float)(rect.offset.y + rect.extent.height) / sh_;
        mc.cell[0] = (mc.rect[2] - mc.rect[0]) / kMeterSize;
        mc.cell[1] = (mc.rect[3] - mc.rect[1]) / kMeterSize;
        const VkRect2D whole = {{0, 0}, {(uint32_t)kMeterSize, (uint32_t)kMeterSize}};
        DrawQuad(rtMeter_, kPsRelightMeter, Blend::Opaque, &mc, sizeof(mc), lit, nullptr, nullptr, linearSampler_, Viewport(0.0f, 0.0f, (float)kMeterSize, (float)kMeterSize),
                 &whole, 1);

        const int prev = rtAdaptCur_;
        rtAdaptCur_ ^= 1;
        AdaptCB ad = {};
        ad.params[0] = rtAdaptValid_ ? 1.0f - std::exp(-std::clamp(frame.seconds, 0.0f, 1.0f) * kAdaptPerSecond) : 1.0f;
        ad.params[1] = kExposureKey;
        ad.params[2] = kExposureMin;
        ad.params[3] = kExposureMax;
        const VkRect2D pixel = {{0, 0}, {1, 1}};
        DrawQuad(rtAdapt_[rtAdaptCur_], kPsRelightAdapt, Blend::Opaque, &ad, sizeof(ad), &rtMeter_, &rtAdapt_[prev], nullptr, pointSampler_, Viewport(0.0f, 0.0f, 1.0f, 1.0f),
                 &pixel, 1);
        rtAdaptValid_ = true;
    }

    // out: into the 3D view, with the game's depth, over what is there; and the air in front
    {
        const uint64_t key = (uint64_t)(uint32_t)sceneFormat_ | (uint64_t)samples_ << 40;
        VkPipeline pipe = VK_NULL_HANDLE;
        auto it = rtOutPipes_.find(key);
        if (it != rtOutPipes_.end()) {
            pipe = it->second;
        } else {
            pipe = RtPipeline(rtVs_, rtOutPs_, rtPicLayout_, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, &sceneFormat_, 1, true, true, samples_);
            rtOutPipes_[key] = pipe;
        }
        Image* from[5] = {lit, &rtDepth_, &rtAdapt_[rtAdaptCur_], &rtAirC_[rtAirCur_], &rtAirH_[rtAirCur_]};
        const VkDescriptorSet set = pipe ? RtPicSet(&cb, sizeof(cb), from, airPass ? 5 : 3) : VK_NULL_HANDLE;
        if (set) {
            BeginPass(&color_, &depth_);
            vkCmdBindPipeline(cmd_, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
            vkCmdBindDescriptorSets(cmd_, VK_PIPELINE_BIND_POINT_GRAPHICS, rtPicLayout_, 0, 1, &set, 0, nullptr);
            const VkViewport vp = Viewport(0.0f, 0.0f, (float)sw_, (float)sh_);
            vkCmdSetViewport(cmd_, 0, 1, &vp);
            vkCmdSetScissor(cmd_, 0, 1, &rect);
            vkCmdDraw(cmd_, 3, 1, 0, 0);
            if (timing_) {   // (the step ends here only when it is timed: the game's drawing goes on in the same pass)
                EndPass();
                Mark("into the view");
            }
        } else if (rtWarnings_++ < 4) {
            LOGE("vulkan: the ray-traced picture could not be drawn into the view for a frame");
        }
        boundPipeline_ = VK_NULL_HANDLE;
        boundSet_ = VK_NULL_HANDLE;
        haveApplied_ = false;
        viewportSet_ = false;
    }

    rtTracedFrame_ = true;
    if (post_) sceneDirty_ = true;
    frameResolved_ = false;
    return true;
}

}  // namespace hw::render
