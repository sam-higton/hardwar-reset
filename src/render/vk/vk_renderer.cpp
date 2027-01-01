// The Vulkan renderer: start-up, memory, the two command lists, the window, reading back.
// See vk_renderer.h.
#include "vk_renderer.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <string>

#include "common/log.h"
#include "common/png.h"

#include "shaders_vk/ao_blur_ps.h"
#include "shaders_vk/ao_ps.h"
#include "shaders_vk/bloom_ps.h"
#include "shaders_vk/final_ps.h"
#include "shaders_vk/lin_ms_ps.h"
#include "shaders_vk/lin_ps.h"
#include "shaders_vk/overlay_ps.h"
#include "shaders_vk/overlay_scaled_ps.h"
#include "shaders_vk/prep_ps.h"
#include "shaders_vk/present_ps.h"
#include "shaders_vk/quad_vs.h"
#include "shaders_vk/relight_adapt_ps.h"
#include "shaders_vk/relight_meter_ps.h"
#include "shaders_vk/scene_ps.h"
#include "shaders_vk/scene_vs.h"

namespace hw::render {

using namespace hw::gfx;
using namespace hw::vk;

namespace {

const VkDeviceSize kChunkBytes = 8u << 20;   // vertices, constants and uploads of a frame; more chunks are added when one fills
const VkDeviceSize kConstantsBytes = 256;    // every block of shader constants gets this much, which is also the strictest alignment Vulkan allows a card to ask for
const uint64_t kWaitNs = 30ull * 1000 * 1000 * 1000;

std::string Lower(const char* s) {
    std::string out(s);
    for (char& c : out) c = (char)tolower((unsigned char)c);
    return out;
}

// What a picture set up in a given way is used by, for the hand-over between two uses.
void UseOf(VkImageLayout layout, VkPipelineStageFlags* stage, VkAccessFlags* access) {
    switch (layout) {
        case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL:
            *stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
            *access = VK_ACCESS_TRANSFER_WRITE_BIT;
            break;
        case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
            *stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
            *access = VK_ACCESS_TRANSFER_READ_BIT;
            break;
        case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
            *stage = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
            *access = VK_ACCESS_SHADER_READ_BIT;
            break;
        case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
            *stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
            *access = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
            break;
        case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:
            *stage = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
            *access = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
            break;
        case VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL:
            *stage = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
            *access = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
            break;
        default:   // not set up yet: nothing to wait for
            *stage = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
            *access = 0;
            break;
    }
}

VkBlendFactor MapBlend(uint8_t b, bool alphaChannel) {   // D3DBLEND_*, as in the Direct3D 11 renderer
    switch (b) {
        case 1: return VK_BLEND_FACTOR_ZERO;
        case 2: return VK_BLEND_FACTOR_ONE;
        case 3: return alphaChannel ? VK_BLEND_FACTOR_SRC_ALPHA : VK_BLEND_FACTOR_SRC_COLOR;
        case 4: return alphaChannel ? VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA : VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
        case 5: return VK_BLEND_FACTOR_SRC_ALPHA;
        case 6: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        case 7: return VK_BLEND_FACTOR_DST_ALPHA;
        case 8: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
        case 9: return alphaChannel ? VK_BLEND_FACTOR_DST_ALPHA : VK_BLEND_FACTOR_DST_COLOR;
        case 10: return alphaChannel ? VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA : VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
        case 11: return alphaChannel ? VK_BLEND_FACTOR_ONE : VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
        default: return VK_BLEND_FACTOR_ONE;
    }
}

}  // namespace

Backend* CreateVulkanBackend() { return new VulkanBackend(); }

bool ProbeVulkan(std::string* card, bool* rays, std::string* why) {
    VulkanBackend b;
    return b.Probe(card, rays, why);
}

namespace {
// HWRT_VK_NONE=1 in the environment: as on a computer without Vulkan, for testing what happens there.
bool VulkanSwitchedOff() {
    char none[8] = "";
    return GetEnvironmentVariableA("HWRT_VK_NONE", none, sizeof(none)) > 0 && none[0] == '1';
}
}  // namespace

VulkanBackend::~VulkanBackend() { DestroyAll(); }

bool VulkanBackend::Ok(VkResult result, const char* what) {
    if (result == VK_SUCCESS) return true;
    if (result == VK_ERROR_DEVICE_LOST) Lost(what);
    static unsigned reported = 0;
    if (reported++ < 12) LOGE("vulkan: %s failed (%s)", what, ResultName(result));
    return false;
}

// The graphics card (or its driver) gave up on this program. Nothing more can be drawn with it,
// so the helper ends; the runtime in the game notices and goes on with its own renderer.
void VulkanBackend::Lost(const char* what) {
    if (lost_) return;
    lost_ = true;
    LOGE("vulkan: the graphics card stopped answering (while %s). The render helper ends here", what);
    LogFlush();
    TerminateProcess(GetCurrentProcess(), 7);
}

bool VulkanBackend::Init(HWND window, const Settings& settings) {
    hwnd_ = window;
    set_ = settings;

    const char* missing = nullptr;
    if (VulkanSwitchedOff()) {
        LOGE("vulkan: this machine has no Vulkan that can be used (switched off by HWRT_VK_NONE)");
        return false;
    }
    if (!LoadLoader(&missing)) {
        LOGE("vulkan: this machine has no Vulkan that can be used (%s was not found)", missing);
        return false;
    }
    uint32_t version = VK_API_VERSION_1_0;
    vkEnumerateInstanceVersion(&version);
    if (version < VK_API_VERSION_1_3) {
        LOGE("vulkan: Vulkan 1.3 is needed; this machine's is %u.%u", VK_API_VERSION_MAJOR(version), VK_API_VERSION_MINOR(version));
        return false;
    }

    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "Hardwar Reset";
    app.pEngineName = "Hardwar Reset";
    app.apiVersion = VK_API_VERSION_1_3;
    const char* instanceExtensions[] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_WIN32_SURFACE_EXTENSION_NAME};
    VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    ici.enabledExtensionCount = 2;
    ici.ppEnabledExtensionNames = instanceExtensions;
    if (!Ok(vkCreateInstance(&ici, nullptr, &instance_), "starting Vulkan")) return false;
    if (!LoadInstanceFunctions(instance_, &missing)) {
        LOGE("vulkan: this machine's Vulkan lacks %s", missing);
        return false;
    }

    VkWin32SurfaceCreateInfoKHR sci = {VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
    sci.hinstance = GetModuleHandleW(nullptr);
    sci.hwnd = hwnd_;
    if (!Ok(vkCreateWin32SurfaceKHR(instance_, &sci, nullptr, &surface_), "attaching to the window")) return false;

    if (!ChooseDevice() || !CreateDevice() || !CreateFixedObjects()) return false;
    {
        // For tests: HWRT_VK_TIMES=1 has the graphics card's clock read between the steps of each
        // frame, and what each step took on average said in the log at the end.
        char times[8] = "";
        if (GetEnvironmentVariableA("HWRT_VK_TIMES", times, sizeof(times)) > 0 && times[0] == '1') {
            uint32_t qn = 0;
            vkGetPhysicalDeviceQueueFamilyProperties(gpu_, &qn, nullptr);
            std::vector<VkQueueFamilyProperties> families(qn);
            vkGetPhysicalDeviceQueueFamilyProperties(gpu_, &qn, families.data());
            timing_ = queueFamily_ < qn && families[queueFamily_].timestampValidBits == 64 && limits_.timestampPeriod > 0.0f;
            for (FrameCtx& f : frames_) {
                VkQueryPoolCreateInfo qi = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
                qi.queryType = VK_QUERY_TYPE_TIMESTAMP;
                qi.queryCount = kMaxMarks;
                timing_ = timing_ && vkCreateQueryPool(dev_, &qi, nullptr, &f.marks) == VK_SUCCESS;
            }
            if (!timing_) LOGE("vulkan: [times] this graphics card's clock cannot be read; no times");
        }
    }
    if (rtDevice_) {
        rtOn_ = RtInit();
        if (!rtOn_) {
            RtDestroy();
            LOGE("vulkan: the ray-traced picture could not be set up; the picture is the game's own");
        }
    }
    post_ = WantsPost();

    // For tests: HWRT_VK_WINDOW_SHOT=<path and start of a file name> saves the picture that
    // goes to the window itself (not the frame it is made from, which ReadFrame gives) at the
    // frames listed in HWRT_VK_WINDOW_SHOT_FRAMES (numbers counted from 1, with commas), as
    // <start><frame>.png. This is how the last step, onto the window, is checked without
    // anything being seen on a screen.
    wchar_t shot[MAX_PATH] = L"", shotFrames[256] = L"";
    if (GetEnvironmentVariableW(L"HWRT_VK_WINDOW_SHOT", shot, MAX_PATH) > 0 && GetEnvironmentVariableW(L"HWRT_VK_WINDOW_SHOT_FRAMES", shotFrames, 256) > 0) {
        windowShot_ = shot;
        for (const wchar_t* t = shotFrames; *t;) {
            wchar_t* next = nullptr;
            long n = wcstol(t, &next, 10);
            if (next == t) break;
            if (n > 0) windowShotFrames_.push_back((int)n);
            t = *next == L',' ? next + 1 : next;
        }
    }
    batch_.reserve(kMaxBatchVertices + 64);

    cur_ = 0;
    BeginFrame();
    // the stand-in texture, black
    ToLayout(dummy_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    const VkClearColorValue zero = {};
    const VkImageSubresourceRange all = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(cmd_, dummy_.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &zero, 1, &all);
    ToLayout(dummy_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);

    // A window without any area yet gets its pictures when it has one. With an area, not
    // getting them means this window cannot be drawn into from here, and Vulkan is of no use.
    RECT rc = {};
    GetClientRect(hwnd_, &rc);
    if (rc.right > rc.left && rc.bottom > rc.top && !EnsureSwapchain()) {
        LOGE("vulkan: the game's window cannot be drawn into");
        return false;
    }
    return true;
}

// What Init would find, without a window and without starting anything: see ProbeVulkan.
bool VulkanBackend::Probe(std::string* card, bool* rays, std::string* why) {
    *rays = false;
    card->clear();
    const char* missing = nullptr;
    if (VulkanSwitchedOff() || !LoadLoader(&missing)) {
        *why = "this computer has no Vulkan (its graphics driver is too old, or has none)";
        return false;
    }
    uint32_t version = VK_API_VERSION_1_0;
    vkEnumerateInstanceVersion(&version);
    if (version < VK_API_VERSION_1_3) {
        char text[96];
        snprintf(text, sizeof(text), "Vulkan 1.3 is needed, and this computer's is %u.%u", VK_API_VERSION_MAJOR(version), VK_API_VERSION_MINOR(version));
        *why = text;
        return false;
    }
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "Hardwar Reset";
    app.pEngineName = "Hardwar Reset";
    app.apiVersion = VK_API_VERSION_1_3;
    const char* instanceExtensions[] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_WIN32_SURFACE_EXTENSION_NAME};   // as Init asks for
    VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    ici.enabledExtensionCount = 2;
    ici.ppEnabledExtensionNames = instanceExtensions;
    if (vkCreateInstance(&ici, nullptr, &instance_) != VK_SUCCESS || !LoadInstanceFunctions(instance_, &missing)) {
        *why = "Vulkan could not be started on this computer";
        return false;
    }
    if (!ChooseDevice()) {   // (no window here: every card that could draw counts)
        *why = "no graphics card here has a driver with what the Vulkan renderer needs (Vulkan 1.3)";
        return false;
    }
    *card = deviceName_;
    uint32_t en = 0;
    vkEnumerateDeviceExtensionProperties(gpu_, nullptr, &en, nullptr);
    std::vector<VkExtensionProperties> list(en);
    if (en) vkEnumerateDeviceExtensionProperties(gpu_, nullptr, &en, list.data());
    list.resize(en);
    *rays = RtQuery(list, why);
    return true;
}

// The card to draw with: one that can show pictures in the window, a separate graphics card
// before one built into the processor. HWRT_VK_DEVICE (part of a card's name) in the
// environment picks another, for testing.
bool VulkanBackend::ChooseDevice() {
    uint32_t n = 0;
    vkEnumeratePhysicalDevices(instance_, &n, nullptr);
    std::vector<VkPhysicalDevice> devices(n);
    if (n) vkEnumeratePhysicalDevices(instance_, &n, devices.data());
    devices.resize(n);

    char wanted[128] = "";
    GetEnvironmentVariableA("HWRT_VK_DEVICE", wanted, sizeof(wanted));
    const std::string wantedLower = Lower(wanted);

    int best = -1;
    char bestName[VK_MAX_PHYSICAL_DEVICE_NAME_SIZE] = "";
    for (VkPhysicalDevice d : devices) {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(d, &p);
        const char* why = nullptr;
        uint32_t family = UINT32_MAX;
        if (p.apiVersion < VK_API_VERSION_1_3) {
            why = "its driver is older than Vulkan 1.3";
        } else {
            uint32_t qn = 0;
            vkGetPhysicalDeviceQueueFamilyProperties(d, &qn, nullptr);
            std::vector<VkQueueFamilyProperties> families(qn);
            vkGetPhysicalDeviceQueueFamilyProperties(d, &qn, families.data());
            for (uint32_t i = 0; i < qn && family == UINT32_MAX; ++i) {
                VkBool32 shows = VK_FALSE;
                if (!(families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)) continue;
                if (!surface_ || (vkGetPhysicalDeviceSurfaceSupportKHR(d, i, surface_, &shows) == VK_SUCCESS && shows)) family = i;
            }
            if (family == UINT32_MAX) why = "it cannot show pictures in the game's window";
        }
        if (!why) {
            uint32_t en = 0;
            vkEnumerateDeviceExtensionProperties(d, nullptr, &en, nullptr);
            std::vector<VkExtensionProperties> extensions(en);
            if (en) vkEnumerateDeviceExtensionProperties(d, nullptr, &en, extensions.data());
            bool swapchain = false;
            for (uint32_t i = 0; i < en; ++i) swapchain = swapchain || strcmp(extensions[i].extensionName, VK_KHR_SWAPCHAIN_EXTENSION_NAME) == 0;
            VkPhysicalDeviceVulkan13Features f13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
            VkPhysicalDeviceFeatures2 f = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
            f.pNext = &f13;
            vkGetPhysicalDeviceFeatures2(d, &f);
            if (!swapchain || !f13.dynamicRendering) why = "its driver lacks what the renderer is built on";
        }
        if (why) {
            LOGI("vulkan: '%s' is left out: %s", p.deviceName, why);
            continue;
        }
        int score = p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 4 : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 3 : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU ? 1 : 2;
        if (!wantedLower.empty() && Lower(p.deviceName).find(wantedLower) != std::string::npos) score += 10;
        if (score > best) {
            best = score;
            gpu_ = d;
            queueFamily_ = family;
            limits_ = p.limits;
            memcpy(bestName, p.deviceName, sizeof(bestName));
            version_ = p.apiVersion;
        }
    }
    if (best < 0) {
        LOGE("vulkan: no graphics card here can be used (%u found)", n);
        return false;
    }
    deviceName_ = bestName;
    LOGI("vulkan: device on '%s', Vulkan %u.%u.%u", bestName, VK_API_VERSION_MAJOR(version_), VK_API_VERSION_MINOR(version_), VK_API_VERSION_PATCH(version_));
    return true;
}

bool VulkanBackend::CreateDevice() {
    VkPhysicalDeviceFeatures2 have = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    vkGetPhysicalDeviceFeatures2(gpu_, &have);
    depthClamp_ = have.features.depthClamp != VK_FALSE;
    anisotropic_ = have.features.samplerAnisotropy != VK_FALSE;
    wideLines_ = have.features.wideLines != VK_FALSE && limits_.lineWidthRange[0] <= 1.4f && limits_.lineWidthRange[1] >= 1.4f;

    VkPhysicalDeviceVulkan13Features want13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    want13.dynamicRendering = VK_TRUE;
    VkPhysicalDeviceFeatures2 want = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    want.pNext = &want13;
    want.features.depthClamp = have.features.depthClamp;
    want.features.samplerAnisotropy = have.features.samplerAnisotropy;
    want.features.wideLines = wideLines_ ? VK_TRUE : VK_FALSE;

    // Which pixels a line covers is the driver's choice in Vulkan unless the renderer is allowed
    // to say; where it is, lines are drawn the way Direct3D 11 draws them (see BuildPipeline).
    bool lineChoice = false;
    {
        uint32_t en = 0;
        vkEnumerateDeviceExtensionProperties(gpu_, nullptr, &en, nullptr);
        std::vector<VkExtensionProperties> list(en);
        if (en) vkEnumerateDeviceExtensionProperties(gpu_, nullptr, &en, list.data());
        for (uint32_t i = 0; i < en; ++i) lineChoice = lineChoice || strcmp(list[i].extensionName, VK_EXT_LINE_RASTERIZATION_EXTENSION_NAME) == 0;
    }
    VkPhysicalDeviceLineRasterizationFeaturesEXT lines = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_LINE_RASTERIZATION_FEATURES_EXT};
    if (lineChoice) {
        VkPhysicalDeviceFeatures2 ask = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        ask.pNext = &lines;
        vkGetPhysicalDeviceFeatures2(gpu_, &ask);
        rectangularLines_ = lines.rectangularLines != VK_FALSE;
        bresenhamLines_ = lines.bresenhamLines != VK_FALSE;
        lines.smoothLines = lines.stippledRectangularLines = lines.stippledBresenhamLines = lines.stippledSmoothLines = VK_FALSE;
        lines.pNext = nullptr;
        want13.pNext = &lines;
    }
    LOGD("vulkan: lines as Direct3D 11 draws them: pixel by pixel %s, as rectangles %s, 1.4 pixels wide %s (widths %.2f to %.2f)", bresenhamLines_ ? "yes" : "no",
         rectangularLines_ ? "yes" : "no", wideLines_ ? "yes" : "no", limits_.lineWidthRange[0], limits_.lineWidthRange[1]);

    const float priority = 1.0f;
    VkDeviceQueueCreateInfo qci = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qci.queueFamilyIndex = queueFamily_;
    qci.queueCount = 1;
    qci.pQueuePriorities = &priority;
    const char* extensions[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME, VK_EXT_LINE_RASTERIZATION_EXTENSION_NAME};
    VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    dci.pNext = &want;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    // Ray tracing, where the card has it and the ray-traced picture is wanted (vk_rays.cpp).
    std::vector<const char*> names(extensions, extensions + (lineChoice ? 2 : 1));
    VkPhysicalDeviceVulkan12Features want12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceAccelerationStructureFeaturesKHR wantStructures = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR};
    VkPhysicalDeviceRayQueryFeaturesKHR wantQuery = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR};
    {
        uint32_t en = 0;
        vkEnumerateDeviceExtensionProperties(gpu_, nullptr, &en, nullptr);
        std::vector<VkExtensionProperties> list(en);
        if (en) vkEnumerateDeviceExtensionProperties(gpu_, nullptr, &en, list.data());
        list.resize(en);
        std::string whyNot;
        const bool can = RtQuery(list, &whyNot);
        if (!can) LOGI("vulkan: no ray tracing here: %s", whyNot.c_str());
        else LOGI("vulkan: this graphics card can trace rays%s", set_.lighting != 0 ? "" : " (not asked for: the lighting is the game's own)");
        if (can && set_.lighting != 0) {
            names.push_back(VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME);
            names.push_back(VK_KHR_RAY_QUERY_EXTENSION_NAME);
            names.push_back(VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME);
            want12.bufferDeviceAddress = VK_TRUE;
            want12.shaderSampledImageArrayNonUniformIndexing = VK_TRUE;
            want12.descriptorBindingPartiallyBound = VK_TRUE;
            want12.runtimeDescriptorArray = VK_TRUE;
            wantStructures.accelerationStructure = VK_TRUE;
            wantQuery.rayQuery = VK_TRUE;
            // at the front of the chain of what is asked for
            wantQuery.pNext = want.pNext;
            wantStructures.pNext = &wantQuery;
            want12.pNext = &wantStructures;
            want.pNext = &want12;
            rtDevice_ = true;
        }
    }
    dci.enabledExtensionCount = (uint32_t)names.size();
    dci.ppEnabledExtensionNames = names.data();
    if (!Ok(vkCreateDevice(gpu_, &dci, nullptr, &dev_), "opening the graphics card")) return false;
    const char* missing = nullptr;
    if (!LoadDeviceFunctions(dev_, &missing)) {
        LOGE("vulkan: the graphics driver lacks %s", missing);
        return false;
    }
    if (rtDevice_ && !LoadRayFunctions(dev_, &missing)) {
        LOGE("vulkan: the graphics driver lacks %s; the picture is the game's own", missing);
        rtDevice_ = false;
    }
    vkGetDeviceQueue(dev_, queueFamily_, 0, &queue_);
    vkGetPhysicalDeviceMemoryProperties(gpu_, &memory_);

    // the glow's pictures: a compact format with a range above white where the card draws into it
    VkFormatProperties fp = {};
    vkGetPhysicalDeviceFormatProperties(gpu_, VK_FORMAT_B10G11R11_UFLOAT_PACK32, &fp);
    const VkFormatFeatureFlags needed = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
    bloomFormat_ = (fp.optimalTilingFeatures & needed) == needed ? VK_FORMAT_B10G11R11_UFLOAT_PACK32 : VK_FORMAT_R16G16B16A16_SFLOAT;
    return true;
}

bool VulkanBackend::CreateFixedObjects() {
    VkCommandPoolCreateInfo cpi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    cpi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cpi.queueFamilyIndex = queueFamily_;
    if (!Ok(vkCreateCommandPool(dev_, &cpi, nullptr, &commandPool_), "creating the command pool")) return false;
    for (FrameCtx& f : frames_) {
        VkCommandBufferAllocateInfo cai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        cai.commandPool = commandPool_;
        cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cai.commandBufferCount = 1;
        VkFenceCreateInfo fci = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        VkSemaphoreCreateInfo semi = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        if (!Ok(vkAllocateCommandBuffers(dev_, &cai, &f.cmd), "creating a command list") || !Ok(vkCreateFence(dev_, &fci, nullptr, &f.fence), "creating a fence") ||
            !Ok(vkCreateSemaphore(dev_, &semi, nullptr, &f.acquired), "creating a semaphore") || !Ok(vkCreateSemaphore(dev_, &semi, nullptr, &f.rendered), "creating a semaphore"))
            return false;
    }

    // One layout for every shader: quad_vs and scene_vs read their constants at 0, pixel shaders
    // theirs at 1 and their textures at 8 to 10, with one sampler at 16. (The HLSL registers b, t
    // and s are moved to these numbers when the shaders are compiled: see CMakeLists.txt.)
    const VkDescriptorSetLayoutBinding bindings[] = {
        {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        {8, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        {9, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        {10, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        {16, VK_DESCRIPTOR_TYPE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
    };
    VkDescriptorSetLayoutCreateInfo sli = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    sli.bindingCount = (uint32_t)std::size(bindings);
    sli.pBindings = bindings;
    if (!Ok(vkCreateDescriptorSetLayout(dev_, &sli, nullptr, &setLayout_), "creating the shader layout")) return false;
    VkPipelineLayoutCreateInfo pli = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pli.setLayoutCount = 1;
    pli.pSetLayouts = &setLayout_;
    if (!Ok(vkCreatePipelineLayout(dev_, &pli, nullptr, &layout_), "creating the shader layout")) return false;

    auto module = [&](const unsigned char* bytes, size_t size, VkShaderModule* out) {
        std::vector<uint32_t> words(size / 4);   // the embedded bytes need not sit on a 4-byte boundary
        memcpy(words.data(), bytes, words.size() * 4);
        VkShaderModuleCreateInfo smi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        smi.codeSize = words.size() * 4;
        smi.pCode = words.data();
        return vkCreateShaderModule(dev_, &smi, nullptr, out) == VK_SUCCESS;
    };
    bool ok = module(g_vk_scene_vs, sizeof(g_vk_scene_vs), &sceneVs_) && module(g_vk_quad_vs, sizeof(g_vk_quad_vs), &quadVs_) &&
              module(g_vk_scene_ps, sizeof(g_vk_scene_ps), &ps_[kPsScene]) && module(g_vk_overlay_ps, sizeof(g_vk_overlay_ps), &ps_[kPsOverlay]) &&
              module(g_vk_overlay_scaled_ps, sizeof(g_vk_overlay_scaled_ps), &ps_[kPsOverlayScaled]) &&
              module(g_vk_present_ps, sizeof(g_vk_present_ps), &ps_[kPsPresent]) && module(g_vk_prep_ps, sizeof(g_vk_prep_ps), &ps_[kPsPrep]) &&
              module(g_vk_lin_ps, sizeof(g_vk_lin_ps), &ps_[kPsLin]) && module(g_vk_lin_ms_ps, sizeof(g_vk_lin_ms_ps), &ps_[kPsLinMs]) &&
              module(g_vk_ao_ps, sizeof(g_vk_ao_ps), &ps_[kPsAo]) && module(g_vk_ao_blur_ps, sizeof(g_vk_ao_blur_ps), &ps_[kPsAoBlur]) &&
              module(g_vk_bloom_ps, sizeof(g_vk_bloom_ps), &ps_[kPsBloom]) && module(g_vk_final_ps, sizeof(g_vk_final_ps), &ps_[kPsFinal]) &&
              module(g_vk_relight_meter_ps, sizeof(g_vk_relight_meter_ps), &ps_[kPsRelightMeter]) &&
              module(g_vk_relight_adapt_ps, sizeof(g_vk_relight_adapt_ps), &ps_[kPsRelightAdapt]);
    if (!ok) {
        LOGE("vulkan: shader creation failed");
        return false;
    }

    VkSamplerCreateInfo si = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    si.maxLod = VK_LOD_CLAMP_NONE;
    si.maxAnisotropy = 1.0f;
    si.minFilter = si.magFilter = VK_FILTER_NEAREST;
    if (!Ok(vkCreateSampler(dev_, &si, nullptr, &pointSampler_), "creating a sampler")) return false;
    si.minFilter = si.magFilter = VK_FILTER_LINEAR;
    if (!Ok(vkCreateSampler(dev_, &si, nullptr, &linearSampler_), "creating a sampler")) return false;

    if (!MakeImage(dummy_, 1, 1, VK_FORMAT_B8G8R8A8_UNORM, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT)) {
        LOGE("vulkan: cannot create a texture");
        return false;
    }
    return true;
}

void VulkanBackend::DestroyPipelines(std::unordered_map<uint64_t, VkPipeline>& pipelines) {
    for (auto& p : pipelines)
        if (p.second) vkDestroyPipeline(dev_, p.second, nullptr);
    pipelines.clear();
}

void VulkanBackend::DestroyAll() {
    if (dev_ && vkDeviceWaitIdle) {
        vkDeviceWaitIdle(dev_);
        if (timing_) {
            for (FrameCtx& f : frames_) ReadMarks(f);
            SayTimes();
        }
        for (FrameCtx& f : frames_) {
            if (f.marks) vkDestroyQueryPool(dev_, f.marks, nullptr);
            f.marks = VK_NULL_HANDLE;
        }
        RtDestroy();
        DestroyTargets();
        DestroyImage(overlay_);
        DestroyImage(dummy_);
        for (Tex& t : textures_) DestroyImage(t.img);
        textures_.clear();
        DestroySwapchain();
        DestroyPipelines(scenePipes_);
        DestroyPipelines(quadPipes_);
        for (auto& s : samplers_) vkDestroySampler(dev_, s.second, nullptr);
        samplers_.clear();
        if (pointSampler_) vkDestroySampler(dev_, pointSampler_, nullptr);
        if (linearSampler_) vkDestroySampler(dev_, linearSampler_, nullptr);
        if (sceneVs_) vkDestroyShaderModule(dev_, sceneVs_, nullptr);
        if (quadVs_) vkDestroyShaderModule(dev_, quadVs_, nullptr);
        for (VkShaderModule m : ps_)
            if (m) vkDestroyShaderModule(dev_, m, nullptr);
        if (layout_) vkDestroyPipelineLayout(dev_, layout_, nullptr);
        if (setLayout_) vkDestroyDescriptorSetLayout(dev_, setLayout_, nullptr);
        if (readBuffer_) vkDestroyBuffer(dev_, readBuffer_, nullptr);
        if (readMemory_) vkFreeMemory(dev_, readMemory_, nullptr);
        for (FrameCtx& f : frames_) {
            for (Image& g : f.garbage) DestroyImage(g);
            for (Chunk& c : f.chunks) {
                vkDestroyBuffer(dev_, c.buffer, nullptr);
                vkFreeMemory(dev_, c.memory, nullptr);
            }
            for (VkDescriptorPool p : f.pools) vkDestroyDescriptorPool(dev_, p, nullptr);
            if (f.fence) vkDestroyFence(dev_, f.fence, nullptr);
            if (f.acquired) vkDestroySemaphore(dev_, f.acquired, nullptr);
            if (f.rendered) vkDestroySemaphore(dev_, f.rendered, nullptr);
            f = FrameCtx();
        }
        if (commandPool_) vkDestroyCommandPool(dev_, commandPool_, nullptr);
        vkDestroyDevice(dev_, nullptr);
    }
    dev_ = VK_NULL_HANDLE;
    if (instance_ && surface_ && vkDestroySurfaceKHR) vkDestroySurfaceKHR(instance_, surface_, nullptr);
    surface_ = VK_NULL_HANDLE;
    if (instance_ && vkDestroyInstance) vkDestroyInstance(instance_, nullptr);
    instance_ = VK_NULL_HANDLE;
}

// ---- memory --------------------------------------------------------------------------

int VulkanBackend::MemoryType(uint32_t typeBits, VkMemoryPropertyFlags flags) const {
    for (uint32_t i = 0; i < memory_.memoryTypeCount; ++i)
        if ((typeBits & (1u << i)) && (memory_.memoryTypes[i].propertyFlags & flags) == flags) return (int)i;
    return -1;
}

bool VulkanBackend::MakeBuffer(VkDeviceSize size, VkBufferUsageFlags usage, VkMemoryPropertyFlags flags, VkBuffer* buffer, VkDeviceMemory* memory, uint8_t** data) {
    *buffer = VK_NULL_HANDLE;
    *memory = VK_NULL_HANDLE;
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = size;
    bi.usage = usage;
    bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(dev_, &bi, nullptr, buffer) != VK_SUCCESS) return false;
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(dev_, *buffer, &req);
    int type = MemoryType(req.memoryTypeBits, flags);
    if (type < 0) type = MemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = (uint32_t)type;
    void* mapped = nullptr;
    if (type < 0 || vkAllocateMemory(dev_, &ai, nullptr, memory) != VK_SUCCESS || vkBindBufferMemory(dev_, *buffer, *memory, 0) != VK_SUCCESS ||
        vkMapMemory(dev_, *memory, 0, VK_WHOLE_SIZE, 0, &mapped) != VK_SUCCESS) {
        vkDestroyBuffer(dev_, *buffer, nullptr);
        if (*memory) vkFreeMemory(dev_, *memory, nullptr);
        *buffer = VK_NULL_HANDLE;
        *memory = VK_NULL_HANDLE;
        return false;
    }
    *data = (uint8_t*)mapped;
    return true;
}

// A picture with its memory and its view. Quiet: the caller says what could not be made.
bool VulkanBackend::MakeImage(Image& img, int w, int h, VkFormat format, VkImageUsageFlags usage, int samples, int mips, VkImageAspectFlags aspect) {
    img = Image();
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.format = format;
    ci.extent = {(uint32_t)w, (uint32_t)h, 1};
    ci.mipLevels = (uint32_t)mips;
    ci.arrayLayers = 1;
    ci.samples = (VkSampleCountFlagBits)samples;
    ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = usage;
    ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(dev_, &ci, nullptr, &img.image) != VK_SUCCESS) {
        img = Image();
        return false;
    }
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(dev_, img.image, &req);
    int type = MemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (type < 0) type = MemoryType(req.memoryTypeBits, 0);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = (uint32_t)type;
    VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = img.image;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = format;
    vi.subresourceRange = {aspect, 0, (uint32_t)mips, 0, 1};
    if (type < 0 || vkAllocateMemory(dev_, &ai, nullptr, &img.memory) != VK_SUCCESS || vkBindImageMemory(dev_, img.image, img.memory, 0) != VK_SUCCESS ||
        vkCreateImageView(dev_, &vi, nullptr, &img.view) != VK_SUCCESS) {
        DestroyImage(img);
        return false;
    }
    img.format = format;
    img.aspect = aspect;
    img.w = w;
    img.h = h;
    img.mips = mips;
    img.samples = samples;
    return true;
}

void VulkanBackend::DestroyImage(Image& img) {
    if (img.view) vkDestroyImageView(dev_, img.view, nullptr);
    if (img.image) vkDestroyImage(dev_, img.image, nullptr);
    if (img.memory) vkFreeMemory(dev_, img.memory, nullptr);
    img = Image();
}

// Memory of the current command list for vertices, shader constants and uploads: written now,
// read by the graphics card when the list runs. Never fails short of running out of memory.
VulkanBackend::Slice VulkanBackend::Alloc(VkDeviceSize size, VkDeviceSize align) {
    FrameCtx& f = frames_[cur_];
    for (;;) {
        if (f.chunk < f.chunks.size()) {
            Chunk& c = f.chunks[f.chunk];
            VkDeviceSize at = (f.used + align - 1) / align * align;
            if (at + size <= c.size) {
                f.used = at + size;
                return Slice{c.buffer, at, c.data + at};
            }
            ++f.chunk;
            f.used = 0;
            continue;
        }
        Chunk c;
        c.size = std::max(kChunkBytes, size);
        if (!MakeBuffer(c.size, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &c.buffer, &c.memory, &c.data)) {
            static bool said = false;
            if (!said) LOGE("vulkan: out of memory for a frame's data (%llu bytes asked for)", (unsigned long long)c.size);
            said = true;
            return Slice();
        }
        f.chunks.push_back(c);
    }
}

// ---- the two command lists -------------------------------------------------------------

void VulkanBackend::WaitFrame(FrameCtx& f) {
    if (!f.pending) return;
    VkResult r = vkWaitForFences(dev_, 1, &f.fence, VK_TRUE, kWaitNs);
    if (r == VK_TIMEOUT) Lost("waiting for a frame to be drawn");
    else Ok(r, "waiting for a frame to be drawn");
    vkResetFences(dev_, 1, &f.fence);
    f.pending = false;
}

// Starts recording into the current list, once the graphics card is through with what the list held before.
void VulkanBackend::BeginFrame() {
    FrameCtx& f = frames_[cur_];
    WaitFrame(f);
    if (timing_) ReadMarks(f);
    for (Image& g : f.garbage) DestroyImage(g);
    f.garbage.clear();
    for (VkDescriptorPool p : f.pools) vkResetDescriptorPool(dev_, p, 0);
    f.pool = 0;
    f.sceneSets.clear();
    f.chunk = 0;
    f.used = 0;
    quadSlice_ = Slice();
    drawSlice_ = Slice();
    cbValid_ = false;
    if (rtOn_) RtBeginFrame();
    BeginCommands();
    if (timing_) {
        vkCmdResetQueryPool(cmd_, f.marks, 0, kMaxMarks);
        Mark("start");
    }
}

// ---- times (HWRT_VK_TIMES) ---------------------------------------------------------------------

// The graphics card notes its clock once everything recorded so far is done: the step that ends here.
void VulkanBackend::Mark(const char* step) {
    if (!timing_) return;
    FrameCtx& f = frames_[cur_];
    if (f.markCount >= kMaxMarks) return;
    vkCmdWriteTimestamp(cmd_, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, f.marks, (uint32_t)f.markCount);
    f.markNames[f.markCount++] = step;
}

// A finished frame's clock readings, added to the sums.
void VulkanBackend::ReadMarks(FrameCtx& f) {
    const int n = f.markCount;
    const bool traced = f.marksTraced;
    f.markCount = 0;
    f.marksTraced = false;
    if (n < 2) return;
    uint64_t t[kMaxMarks] = {};
    if (vkGetQueryPoolResults(dev_, f.marks, 0, (uint32_t)n, sizeof(uint64_t) * n, t, sizeof(uint64_t), VK_QUERY_RESULT_64_BIT) != VK_SUCCESS) return;
    std::vector<StepTime>& sums = traced ? tracedTimes_ : plainTimes_;
    ++(traced ? tracedTimed_ : plainTimed_);
    for (int i = 1; i < n; ++i) {
        const double ms = (double)(t[i] - t[i - 1]) * limits_.timestampPeriod * 1e-6;
        size_t k = 0;
        while (k < sums.size() && strcmp(sums[k].step, f.markNames[i]) != 0) ++k;
        if (k == sums.size()) sums.push_back(StepTime{f.markNames[i], 0.0});
        sums[k].ms += ms;
    }
}

void VulkanBackend::SayTimes() {
    for (int which = 0; which < 2; ++which) {
        const std::vector<StepTime>& sums = which ? plainTimes_ : tracedTimes_;
        const int frames = which ? plainTimed_ : tracedTimed_;
        if (frames <= 0) continue;
        std::string steps;
        double all = 0.0;
        for (const StepTime& s : sums) {
            char one[96];
            snprintf(one, sizeof(one), "%s%s %.2f", steps.empty() ? "" : ", ", s.step, s.ms / frames);
            steps += one;
            all += s.ms;
        }
        LOGI("vulkan: [times] %d %s frames at %dx%d (view %dx%d, %d samples), %.2f ms each on the graphics card: %s", frames, which ? "other" : "ray-traced", rw_, rh_, sw_, sh_,
             samples_, all / frames, steps.c_str());
    }
}

void VulkanBackend::BeginCommands() {
    cmd_ = frames_[cur_].cmd;
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    Ok(vkBeginCommandBuffer(cmd_, &bi), "starting a command list");   // also empties it
    inPass_ = false;
    passColor_ = passDepth_ = nullptr;
    boundPipeline_ = VK_NULL_HANDLE;
    boundSet_ = VK_NULL_HANDLE;
    haveApplied_ = false;
    viewportSet_ = false;
}

// Hands the current list to the graphics card.
bool VulkanBackend::Submit(VkSemaphore waitFor, VkSemaphore signal) {
    EndPass();
    FrameCtx& f = frames_[cur_];
    Ok(vkEndCommandBuffer(f.cmd), "closing a command list");
    const VkPipelineStageFlags stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
    if (waitFor) {
        si.waitSemaphoreCount = 1;
        si.pWaitSemaphores = &waitFor;
        si.pWaitDstStageMask = &stage;
    }
    si.commandBufferCount = 1;
    si.pCommandBuffers = &f.cmd;
    if (signal) {
        si.signalSemaphoreCount = 1;
        si.pSignalSemaphores = &signal;
    }
    f.pending = Ok(vkQueueSubmit(queue_, 1, &si, f.fence), "handing a frame to the graphics card");
    return f.pending;
}

// Has everything recorded so far carried out now, and goes on recording in the same list
// (its memory and descriptor sets stay as they are).
bool VulkanBackend::SubmitAndWait() {
    bool ok = Submit(VK_NULL_HANDLE, VK_NULL_HANDLE);
    WaitFrame(frames_[cur_]);
    BeginCommands();
    return ok;
}

// Nothing recorded or running uses any picture after this: what is needed before pictures are replaced.
void VulkanBackend::Drain() {
    SubmitAndWait();
    vkDeviceWaitIdle(dev_);
}

// ---- pictures: what they are set up for, and passes ---------------------------------------

void VulkanBackend::LayoutBarrier(VkImage image, VkImageAspectFlags aspect, VkImageLayout from, VkImageLayout to, VkPipelineStageFlags fromStage,
                                  VkAccessFlags fromAccess, VkPipelineStageFlags toStage, VkAccessFlags toAccess, uint32_t firstMip, uint32_t mipCount) {
    VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.srcAccessMask = fromAccess;
    b.dstAccessMask = toAccess;
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = image;
    b.subresourceRange = {aspect, firstMip, mipCount, 0, 1};
    vkCmdPipelineBarrier(cmd_, fromStage, toStage, 0, 0, nullptr, 0, nullptr, 1, &b);
}

void VulkanBackend::ToLayout(Image& img, VkImageLayout to) {
    if (img.layout == to) return;
    EndPass();
    VkPipelineStageFlags fromStage, toStage;
    VkAccessFlags fromAccess, toAccess;
    UseOf(img.layout, &fromStage, &fromAccess);
    UseOf(to, &toStage, &toAccess);
    LayoutBarrier(img.image, img.aspect, img.layout, to, fromStage, fromAccess, toStage, toAccess, 0, (uint32_t)img.mips);
    img.layout = to;
}

// Drawing goes onto `color` (and tests against `depth`) from here on. What the pictures hold is
// kept, unless a clear colour is given.
void VulkanBackend::BeginPass(Image* color, Image* depth, const float* clearColor) {
    if (inPass_ && passColor_ == color && passDepth_ == depth && !clearColor) return;
    EndPass();
    ToLayout(*color, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    if (depth) ToLayout(*depth, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
    VkRenderingAttachmentInfo ca = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    ca.imageView = color->view;
    ca.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    ca.loadOp = clearColor ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
    ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    if (clearColor) memcpy(ca.clearValue.color.float32, clearColor, sizeof(float) * 4);
    VkRenderingAttachmentInfo da = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    if (depth) {
        da.imageView = depth->view;
        da.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        da.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        da.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    }
    VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO};
    ri.renderArea = {{0, 0}, {(uint32_t)color->w, (uint32_t)color->h}};
    ri.layerCount = 1;
    ri.colorAttachmentCount = 1;
    ri.pColorAttachments = &ca;
    ri.pDepthAttachment = depth ? &da : nullptr;
    vkCmdBeginRendering(cmd_, &ri);
    inPass_ = true;
    passColor_ = color;
    passDepth_ = depth;
    viewportSet_ = false;
}

void VulkanBackend::EndPass() {
    if (!inPass_) return;
    vkCmdEndRendering(cmd_);
    inPass_ = false;
    passColor_ = passDepth_ = nullptr;
}

// ---- pipelines and descriptor sets ---------------------------------------------------------

// A pipeline is Vulkan's fixed combination of shaders and drawing state. `scene` ones draw the
// game's vertices with a depth buffer (culling and the depth test are set per batch); the
// others draw one rectangle with quad_vs.
VkPipeline VulkanBackend::BuildPipeline(bool scene, int ps, VkPrimitiveTopology topology, const VkPipelineColorBlendAttachmentState& blend, VkFormat colorFormat,
                                        int samples) {
    VkPipelineShaderStageCreateInfo stages[2] = {};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = scene ? sceneVs_ : quadVs_;
    stages[0].pName = "main";
    stages[1] = stages[0];
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = ps_[ps];

    // gfx::Vertex, as the Direct3D 11 input layout has it
    const VkVertexInputBindingDescription binding = {0, sizeof(Vertex), VK_VERTEX_INPUT_RATE_VERTEX};
    const VkVertexInputAttributeDescription attributes[4] = {
        {0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 0},
        {1, 0, VK_FORMAT_B8G8R8A8_UNORM, 16},
        {2, 0, VK_FORMAT_B8G8R8A8_UNORM, 20},
        {3, 0, VK_FORMAT_R32G32_SFLOAT, 24},
    };
    VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    if (scene) {
        vi.vertexBindingDescriptionCount = 1;
        vi.pVertexBindingDescriptions = &binding;
        vi.vertexAttributeDescriptionCount = 4;
        vi.pVertexAttributeDescriptions = attributes;
    }
    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = topology;
    VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = 1;
    vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.depthClampEnable = scene && depthClamp_ ? VK_TRUE : VK_FALSE;   // the game clips to its own near and far planes; z is clamped in the vertex shader
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.frontFace = VK_FRONT_FACE_CLOCKWISE;   // judged on screen, as Direct3D does
    rs.lineWidth = 1.0f;
    // Direct3D 11 draws a line pixel by pixel when there is one sample per pixel, and as a
    // rectangle 1.4 pixels wide when there are more (its rasteriser's MultisampleEnable). A
    // driver that does not offer rectangles (AMD's) still gets the width, on lines of its own kind.
    VkPipelineRasterizationLineStateCreateInfoEXT line = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_LINE_STATE_CREATE_INFO_EXT};
    if (topology == VK_PRIMITIVE_TOPOLOGY_LINE_LIST) {
        if (samples > 1 ? rectangularLines_ : bresenhamLines_) {
            line.lineRasterizationMode = samples > 1 ? VK_LINE_RASTERIZATION_MODE_RECTANGULAR_EXT : VK_LINE_RASTERIZATION_MODE_BRESENHAM_EXT;
            rs.pNext = &line;
        }
        if (samples > 1 && wideLines_) rs.lineWidth = 1.4f;
    }
    VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = (VkSampleCountFlagBits)samples;
    VkPipelineDepthStencilStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    ds.depthTestEnable = VK_TRUE;
    ds.depthWriteEnable = VK_TRUE;
    ds.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
    VkPipelineColorBlendStateCreateInfo cb = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = 1;
    cb.pAttachments = &blend;
    const VkDynamicState dynamic[6] = {VK_DYNAMIC_STATE_VIEWPORT,          VK_DYNAMIC_STATE_SCISSOR,            VK_DYNAMIC_STATE_CULL_MODE,
                                       VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE, VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE, VK_DYNAMIC_STATE_DEPTH_COMPARE_OP};
    VkPipelineDynamicStateCreateInfo dy = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dy.dynamicStateCount = scene ? 6 : 2;
    dy.pDynamicStates = dynamic;
    VkPipelineRenderingCreateInfo ri = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    ri.colorAttachmentCount = 1;
    ri.pColorAttachmentFormats = &colorFormat;
    ri.depthAttachmentFormat = scene ? VK_FORMAT_D32_SFLOAT : VK_FORMAT_UNDEFINED;

    VkGraphicsPipelineCreateInfo ci = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    ci.pNext = &ri;
    ci.stageCount = 2;
    ci.pStages = stages;
    ci.pVertexInputState = &vi;
    ci.pInputAssemblyState = &ia;
    ci.pViewportState = &vp;
    ci.pRasterizationState = &rs;
    ci.pMultisampleState = &ms;
    ci.pDepthStencilState = scene ? &ds : nullptr;
    ci.pColorBlendState = &cb;
    ci.pDynamicState = &dy;
    ci.layout = layout_;
    VkPipeline p = VK_NULL_HANDLE;
    if (!Ok(vkCreateGraphicsPipelines(dev_, VK_NULL_HANDLE, 1, &ci, nullptr, &p), "creating a pipeline")) return VK_NULL_HANDLE;
    return p;
}

VkPipeline VulkanBackend::ScenePipeline(const DrawState& s) {
    uint64_t key = (s.blendEnable ? (1u | (uint32_t)s.srcBlend << 8 | (uint32_t)s.dstBlend << 16) : 0) | (uint64_t)s.topology << 24;
    auto it = scenePipes_.find(key);
    if (it != scenePipes_.end()) return it->second;
    VkPipelineColorBlendAttachmentState att = {};
    att.blendEnable = s.blendEnable ? VK_TRUE : VK_FALSE;
    att.srcColorBlendFactor = MapBlend(s.srcBlend, false);
    att.dstColorBlendFactor = MapBlend(s.dstBlend, false);
    att.colorBlendOp = VK_BLEND_OP_ADD;
    att.srcAlphaBlendFactor = MapBlend(s.srcBlend, true);
    att.dstAlphaBlendFactor = MapBlend(s.dstBlend, true);
    att.alphaBlendOp = VK_BLEND_OP_ADD;
    att.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    VkPrimitiveTopology topology = s.topology == (uint8_t)Topology::Lines    ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST
                                   : s.topology == (uint8_t)Topology::Points ? VK_PRIMITIVE_TOPOLOGY_POINT_LIST
                                                                             : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipeline p = BuildPipeline(true, kPsScene, topology, att, sceneFormat_, samples_);
    scenePipes_[key] = p;
    return p;
}

VkPipeline VulkanBackend::QuadPipeline(int ps, VkFormat format, Blend blend, int samples) {
    uint64_t key = (uint64_t)ps | (uint64_t)(uint32_t)format << 8 | (uint64_t)blend << 44 | (uint64_t)samples << 48;
    auto it = quadPipes_.find(key);
    if (it != quadPipes_.end()) return it->second;
    VkPipelineColorBlendAttachmentState att = {};
    att.blendEnable = blend == Blend::Opaque ? VK_FALSE : VK_TRUE;
    att.srcColorBlendFactor = att.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    att.dstColorBlendFactor = att.dstAlphaBlendFactor = blend == Blend::Add ? VK_BLEND_FACTOR_ONE : blend == Blend::Premultiplied ? VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA : VK_BLEND_FACTOR_ZERO;
    att.colorBlendOp = att.alphaBlendOp = VK_BLEND_OP_ADD;
    att.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    VkPipeline p = BuildPipeline(false, ps, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, att, format, samples);
    quadPipes_[key] = p;
    return p;
}

// A descriptor set says which constants, textures and sampler a draw reads. They come from
// pools that belong to the current command list and are emptied when it is reused.
VkDescriptorSet VulkanBackend::AllocSet() {
    FrameCtx& f = frames_[cur_];
    for (;;) {
        if (f.pool == f.pools.size()) {
            const VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1024}, {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1536}, {VK_DESCRIPTOR_TYPE_SAMPLER, 512}};
            VkDescriptorPoolCreateInfo pi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
            pi.maxSets = 512;
            pi.poolSizeCount = (uint32_t)std::size(sizes);
            pi.pPoolSizes = sizes;
            VkDescriptorPool pool = VK_NULL_HANDLE;
            if (!Ok(vkCreateDescriptorPool(dev_, &pi, nullptr, &pool), "creating a descriptor pool")) return VK_NULL_HANDLE;
            f.pools.push_back(pool);
        }
        VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = f.pools[f.pool];
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &setLayout_;
        VkDescriptorSet set = VK_NULL_HANDLE;
        VkResult r = vkAllocateDescriptorSets(dev_, &ai, &set);
        if (r == VK_SUCCESS) return set;
        if (r != VK_ERROR_OUT_OF_POOL_MEMORY && r != VK_ERROR_FRAGMENTED_POOL) {
            Ok(r, "creating a descriptor set");
            return VK_NULL_HANDLE;
        }
        ++f.pool;   // this pool is full
    }
}

void VulkanBackend::WriteSet(VkDescriptorSet set, VkBuffer vsConstants, VkBuffer psConstants, const VkImageView views[3], const VkImageLayout layouts[3],
                             VkSampler sampler) {
    const VkDescriptorBufferInfo buffers[2] = {{vsConstants, 0, kConstantsBytes}, {psConstants, 0, kConstantsBytes}};
    VkDescriptorImageInfo images[4] = {};
    for (int i = 0; i < 3; ++i) {
        images[i].imageView = views[i] ? views[i] : dummy_.view;
        images[i].imageLayout = views[i] ? layouts[i] : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    }
    images[3].sampler = sampler;
    VkWriteDescriptorSet w[6] = {};
    for (VkWriteDescriptorSet& x : w) {
        x.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        x.dstSet = set;
        x.descriptorCount = 1;
    }
    for (int i = 0; i < 2; ++i) {
        w[i].dstBinding = (uint32_t)i;
        w[i].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
        w[i].pBufferInfo = &buffers[i];
    }
    for (int i = 0; i < 3; ++i) {
        w[2 + i].dstBinding = (uint32_t)(8 + i);
        w[2 + i].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        w[2 + i].pImageInfo = &images[i];
    }
    w[5].dstBinding = 16;
    w[5].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
    w[5].pImageInfo = &images[3];
    vkUpdateDescriptorSets(dev_, 6, w, 0, nullptr);
}

// ---- the window --------------------------------------------------------------------------

void VulkanBackend::DestroySwapchain() {
    for (VkImageView v : swapViews_) vkDestroyImageView(dev_, v, nullptr);
    swapViews_.clear();
    swapImages_.clear();
    if (swap_) vkDestroySwapchainKHR(dev_, swap_, nullptr);
    swap_ = VK_NULL_HANDLE;
}

// Keeps the window's pictures the size of its client area. False while there is nothing to show into.
bool VulkanBackend::EnsureSwapchain() {
    RECT rc;
    if (!GetClientRect(hwnd_, &rc)) return false;
    int w = rc.right - rc.left, h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) return false;
    if (swap_ && !swapStale_ && w == clientW_ && h == clientH_) return true;
    return CreateSwapchain(w, h);
}

bool VulkanBackend::CreateSwapchain(int clientW, int clientH) {
    vkDeviceWaitIdle(dev_);   // the frame on its way may still be drawing into the old ones

    VkSurfaceCapabilitiesKHR caps = {};
    if (!Ok(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(gpu_, surface_, &caps), "asking what the window takes")) return false;
    VkExtent2D extent = caps.currentExtent;
    if (extent.width == UINT32_MAX) {
        extent.width = std::clamp((uint32_t)clientW, caps.minImageExtent.width, caps.maxImageExtent.width);
        extent.height = std::clamp((uint32_t)clientH, caps.minImageExtent.height, caps.maxImageExtent.height);
    }
    if (extent.width == 0 || extent.height == 0) return false;

    uint32_t n = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(gpu_, surface_, &n, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(n);
    if (n) vkGetPhysicalDeviceSurfaceFormatsKHR(gpu_, surface_, &n, formats.data());
    if (!n) {
        LOGE("vulkan: the window offers no picture format");
        return false;
    }
    // 8 bits a channel shown as they are, like the Direct3D 11 renderer's
    VkSurfaceFormatKHR format = formats[0];
    int rank = 0;
    for (const VkSurfaceFormatKHR& f : formats) {
        if (f.colorSpace != VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) continue;
        int r = f.format == VK_FORMAT_B8G8R8A8_UNORM ? 3 : f.format == VK_FORMAT_R8G8B8A8_UNORM ? 2 : 0;
        if (r > rank) {
            rank = r;
            format = f;
        }
    }
    if (!rank) LOGI("vulkan: the window takes no plain 8-bit picture; colours may be off (format %d)", (int)format.format);

    n = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(gpu_, surface_, &n, nullptr);
    std::vector<VkPresentModeKHR> modes(n);
    if (n) vkGetPhysicalDeviceSurfacePresentModesKHR(gpu_, surface_, &n, modes.data());
    auto has = [&](VkPresentModeKHR m) { return std::find(modes.begin(), modes.end(), m) != modes.end(); };
    // V-sync waits for the screen; without it a frame is shown the moment it is finished
    VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;
    if (!set_.vsync) mode = has(VK_PRESENT_MODE_IMMEDIATE_KHR) ? VK_PRESENT_MODE_IMMEDIATE_KHR : has(VK_PRESENT_MODE_MAILBOX_KHR) ? VK_PRESENT_MODE_MAILBOX_KHR : VK_PRESENT_MODE_FIFO_KHR;

    VkSwapchainCreateInfoKHR ci = {VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    ci.surface = surface_;
    ci.minImageCount = caps.minImageCount + 1;
    if (caps.maxImageCount && ci.minImageCount > caps.maxImageCount) ci.minImageCount = caps.maxImageCount;
    ci.imageFormat = format.format;
    ci.imageColorSpace = format.colorSpace;
    ci.imageExtent = extent;
    ci.imageArrayLayers = 1;
    ci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    swapReadable_ = !windowShotFrames_.empty() && (caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    if (swapReadable_) ci.imageUsage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    ci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.preTransform = caps.currentTransform;
    ci.compositeAlpha = (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR)    ? VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR
                        : (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR) ? VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR
                                                                                              : VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR;
    ci.presentMode = mode;
    ci.clipped = VK_TRUE;
    ci.oldSwapchain = swap_;
    VkSwapchainKHR created = VK_NULL_HANDLE;
    VkResult r = vkCreateSwapchainKHR(dev_, &ci, nullptr, &created);
    DestroySwapchain();
    if (!Ok(r, "creating the window's pictures")) return false;
    swap_ = created;
    swapFormat_ = format.format;

    n = 0;
    vkGetSwapchainImagesKHR(dev_, swap_, &n, nullptr);
    swapImages_.resize(n);
    vkGetSwapchainImagesKHR(dev_, swap_, &n, swapImages_.data());
    swapImages_.resize(n);
    for (VkImage image : swapImages_) {
        VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image = image;
        vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vi.format = swapFormat_;
        vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkImageView view = VK_NULL_HANDLE;
        if (!Ok(vkCreateImageView(dev_, &vi, nullptr, &view), "creating the window's pictures")) {
            DestroySwapchain();
            return false;
        }
        swapViews_.push_back(view);
    }
    swapW_ = (int)extent.width;
    swapH_ = (int)extent.height;
    clientW_ = clientW;
    clientH_ = clientH;
    swapStale_ = false;
    LOGI("vulkan: presenting into a %dx%d window (%s)", swapW_, swapH_,
         mode == VK_PRESENT_MODE_FIFO_KHR ? "waiting for the screen" : mode == VK_PRESENT_MODE_MAILBOX_KHR ? "newest frame at each refresh" : "as soon as a frame is done");
    return true;
}

// The picture that holds the frame as shown.
VulkanBackend::Image& VulkanBackend::Shown() { return post_ ? out_ : samples_ > 1 ? resolved_ : color_; }

PresentRect VulkanBackend::Present() {
    PresentRect out;
    if (!color_.image) return out;
    Flush();
    ++presents_;
    if (!EnsureSwapchain()) {
        // minimised: nothing to show, but what was drawn still has to be carried out
        Submit(VK_NULL_HANDLE, VK_NULL_HANDLE);
        cur_ ^= 1;
        BeginFrame();
        return out;
    }
    FinishScene();
    ResolveFrame();

    // largest rectangle of the frame's shape that fits the window, centred
    double scale = std::min((double)swapW_ / rw_, (double)swapH_ / rh_);
    out.w = std::min(swapW_, (int)std::lround(rw_ * scale));
    out.h = std::min(swapH_, (int)std::lround(rh_ * scale));
    out.x = (swapW_ - out.w) / 2;
    out.y = (swapH_ - out.h) / 2;

    const bool shot = swapReadable_ && std::find(windowShotFrames_.begin(), windowShotFrames_.end(), presents_) != windowShotFrames_.end();
    VkBuffer shotBuffer = VK_NULL_HANDLE;
    VkDeviceMemory shotMemory = VK_NULL_HANDLE;
    uint8_t* shotData = nullptr;

    FrameCtx& f = frames_[cur_];
    uint32_t index = 0;
    VkResult got = vkAcquireNextImageKHR(dev_, swap_, 2000000000ull, f.acquired, VK_NULL_HANDLE, &index);
    if (got == VK_ERROR_OUT_OF_DATE_KHR) {   // the window changed between the check above and here
        swapStale_ = true;
        got = EnsureSwapchain() ? vkAcquireNextImageKHR(dev_, swap_, 2000000000ull, f.acquired, VK_NULL_HANDLE, &index) : VK_NOT_READY;
    }
    bool show = got == VK_SUCCESS || got == VK_SUBOPTIMAL_KHR;
    if (!show) {
        static unsigned warned = 0;
        if (got == VK_ERROR_DEVICE_LOST) Lost("getting the window's next picture");
        if (warned++ < 4) LOGE("vulkan: the window gave no picture to draw into (%s); this frame is not shown", ResultName(got));
        if (got != VK_TIMEOUT && got != VK_NOT_READY) swapStale_ = true;
    }

    if (show) {
        Image& src = Shown();
        ToLayout(src, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        Image back;   // the window's picture; its old contents are of no interest
        back.image = swapImages_[index];
        back.view = swapViews_[index];
        back.format = swapFormat_;
        back.w = swapW_;
        back.h = swapH_;
        back.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        EndPass();
        LayoutBarrier(back.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                      VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, 0, 1);
        const float black[4] = {0, 0, 0, 1};
        BeginPass(&back, nullptr, black);
        bool exact = out.w == rw_ && out.h == rh_;
        bool whole = out.w % rw_ == 0 && out.h % rh_ == 0;
        const VkViewport vp = {(float)out.x, (float)(out.y + out.h), (float)out.w, -(float)out.h, 0.0f, 1.0f};
        const VkRect2D all = {{0, 0}, {(uint32_t)swapW_, (uint32_t)swapH_}};
        DrawQuad(back, kPsPresent, Blend::Opaque, nullptr, 0, &src, nullptr, nullptr, exact || (set_.sharpScaling && whole) ? pointSampler_ : linearSampler_, vp, &all, 1);
        EndPass();
        if (shot && MakeBuffer((VkDeviceSize)swapW_ * swapH_ * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                               VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, &shotBuffer, &shotMemory,
                               &shotData)) {
            // [test] a copy of the window's picture as it is about to be shown
            ToLayout(back, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            VkBufferImageCopy region = {};
            region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.imageExtent = {(uint32_t)swapW_, (uint32_t)swapH_, 1};
            vkCmdCopyImageToBuffer(cmd_, back.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, shotBuffer, 1, &region);
            LayoutBarrier(back.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_PIPELINE_STAGE_TRANSFER_BIT,
                          VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, 1);
        } else {
            LayoutBarrier(back.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                          VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, 1);
        }
        Mark("2D and onto the window");
        if (Submit(f.acquired, f.rendered)) {
            VkPresentInfoKHR pi = {VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
            pi.waitSemaphoreCount = 1;
            pi.pWaitSemaphores = &f.rendered;
            pi.swapchainCount = 1;
            pi.pSwapchains = &swap_;
            pi.pImageIndices = &index;
            VkResult shown = vkQueuePresentKHR(queue_, &pi);
            if (shown == VK_ERROR_OUT_OF_DATE_KHR || shown == VK_SUBOPTIMAL_KHR) {
                swapStale_ = true;
            } else if (shown != VK_SUCCESS) {
                static unsigned warned = 0;
                if (shown == VK_ERROR_DEVICE_LOST) Lost("showing a frame");
                if (warned++ < 4) LOGE("vulkan: showing a frame failed (%s)", ResultName(shown));
                swapStale_ = true;
            }
        }
        if (got == VK_SUBOPTIMAL_KHR) swapStale_ = true;
        if (shotBuffer) {
            WaitFrame(f);
            if (swapFormat_ == VK_FORMAT_R8G8B8A8_UNORM)
                for (size_t i = 0, n = (size_t)swapW_ * swapH_; i < n; ++i) std::swap(shotData[i * 4], shotData[i * 4 + 2]);
            const std::wstring path = windowShot_ + std::to_wstring(presents_) + L".png";
            bool saved = SavePngBGRA(path.c_str(), swapW_, swapH_, shotData, swapW_ * 4);
            LOGI("vulkan: [test] the window's picture of frame %d (%dx%d, frame shown at %d,%d %dx%d) %s %ls", presents_, swapW_, swapH_, out.x, out.y, out.w, out.h,
                 saved ? "saved as" : "could NOT be saved as", path.c_str());
            vkDestroyBuffer(dev_, shotBuffer, nullptr);
            vkFreeMemory(dev_, shotMemory, nullptr);
        }
    } else {
        Submit(VK_NULL_HANDLE, VK_NULL_HANDLE);
    }

    cur_ ^= 1;
    BeginFrame();
    hudThisFrame_ = false;
    late_ = false;

    // the window changed size: keep the frame at the size it is shown at (the game redraws it every frame)
    int w, h;
    WantedRenderSize(w, h);
    if (w != rw_ || h != rh_) CreateTargets(w, h);
    return out;
}

bool VulkanBackend::ReadFrame(std::vector<uint32_t>& bgra, int& width, int& height) {
    if (!color_.image) return false;
    Flush();
    FinishScene();
    ResolveFrame();
    Image& src = Shown();
    VkDeviceSize bytes = (VkDeviceSize)rw_ * rh_ * 4;
    if (readSize_ < bytes) {
        Drain();
        if (readBuffer_) vkDestroyBuffer(dev_, readBuffer_, nullptr);
        if (readMemory_) vkFreeMemory(dev_, readMemory_, nullptr);
        readSize_ = 0;
        if (!MakeBuffer(bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT,
                        &readBuffer_, &readMemory_, &readData_)) {
            LOGE("vulkan: no memory to read a %dx%d frame back", rw_, rh_);
            return false;
        }
        readSize_ = bytes;
    }
    ToLayout(src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    VkBufferImageCopy region = {};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {(uint32_t)rw_, (uint32_t)rh_, 1};
    vkCmdCopyImageToBuffer(cmd_, src.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readBuffer_, 1, &region);
    if (!SubmitAndWait()) return false;
    bgra.resize((size_t)rw_ * rh_);
    memcpy(bgra.data(), readData_, (size_t)bytes);
    width = rw_;
    height = rh_;
    return true;
}

}  // namespace hw::render
