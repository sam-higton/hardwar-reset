#include "vk_api.h"

#include <cstdio>

namespace hw::vk {

#define HWVK_DEFINE(name) PFN_##name name = nullptr;
HWVK_GLOBAL_FUNCTIONS(HWVK_DEFINE)
HWVK_INSTANCE_FUNCTIONS(HWVK_DEFINE)
HWVK_DEVICE_FUNCTIONS(HWVK_DEFINE)
HWVK_RAY_FUNCTIONS(HWVK_DEFINE)
#undef HWVK_DEFINE

namespace {
HMODULE g_loader = nullptr;
PFN_vkGetInstanceProcAddr g_instanceProc = nullptr;
}  // namespace

bool LoadLoader(const char** missing) {
    // From the system folder only: the helper sits in the game's folder, and a vulkan-1.dll put
    // there by anyone else must not be what gets loaded.
    if (!g_loader) g_loader = LoadLibraryExW(L"vulkan-1.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!g_loader) {
        *missing = "vulkan-1.dll";
        return false;
    }
    g_instanceProc = (PFN_vkGetInstanceProcAddr)GetProcAddress(g_loader, "vkGetInstanceProcAddr");
    if (!g_instanceProc) {
        *missing = "vkGetInstanceProcAddr";
        return false;
    }
#define HWVK_LOAD(name)                                \
    name = (PFN_##name)g_instanceProc(nullptr, #name); \
    if (!name) {                                       \
        *missing = #name;                              \
        return false;                                  \
    }
    HWVK_GLOBAL_FUNCTIONS(HWVK_LOAD)
#undef HWVK_LOAD
    return true;
}

bool LoadInstanceFunctions(VkInstance instance, const char** missing) {
#define HWVK_LOAD(name)                                 \
    name = (PFN_##name)g_instanceProc(instance, #name); \
    if (!name) {                                        \
        *missing = #name;                               \
        return false;                                   \
    }
    HWVK_INSTANCE_FUNCTIONS(HWVK_LOAD)
#undef HWVK_LOAD
    return true;
}

bool LoadDeviceFunctions(VkDevice device, const char** missing) {
#define HWVK_LOAD(name)                                    \
    name = (PFN_##name)vkGetDeviceProcAddr(device, #name); \
    if (!name) {                                           \
        *missing = #name;                                  \
        return false;                                      \
    }
    HWVK_DEVICE_FUNCTIONS(HWVK_LOAD)
#undef HWVK_LOAD
    return true;
}

bool LoadRayFunctions(VkDevice device, const char** missing) {
#define HWVK_LOAD(name)                                    \
    name = (PFN_##name)vkGetDeviceProcAddr(device, #name); \
    if (!name) {                                           \
        *missing = #name;                                  \
        return false;                                      \
    }
    HWVK_RAY_FUNCTIONS(HWVK_LOAD)
#undef HWVK_LOAD
    return true;
}

const char* ResultName(VkResult result) {
    switch (result) {
        case VK_SUCCESS: return "VK_SUCCESS";
        case VK_NOT_READY: return "VK_NOT_READY";
        case VK_TIMEOUT: return "VK_TIMEOUT";
        case VK_INCOMPLETE: return "VK_INCOMPLETE";
        case VK_SUBOPTIMAL_KHR: return "VK_SUBOPTIMAL_KHR";
        case VK_ERROR_OUT_OF_HOST_MEMORY: return "VK_ERROR_OUT_OF_HOST_MEMORY";
        case VK_ERROR_OUT_OF_DEVICE_MEMORY: return "VK_ERROR_OUT_OF_DEVICE_MEMORY";
        case VK_ERROR_INITIALIZATION_FAILED: return "VK_ERROR_INITIALIZATION_FAILED";
        case VK_ERROR_DEVICE_LOST: return "VK_ERROR_DEVICE_LOST";
        case VK_ERROR_MEMORY_MAP_FAILED: return "VK_ERROR_MEMORY_MAP_FAILED";
        case VK_ERROR_LAYER_NOT_PRESENT: return "VK_ERROR_LAYER_NOT_PRESENT";
        case VK_ERROR_EXTENSION_NOT_PRESENT: return "VK_ERROR_EXTENSION_NOT_PRESENT";
        case VK_ERROR_FEATURE_NOT_PRESENT: return "VK_ERROR_FEATURE_NOT_PRESENT";
        case VK_ERROR_INCOMPATIBLE_DRIVER: return "VK_ERROR_INCOMPATIBLE_DRIVER";
        case VK_ERROR_TOO_MANY_OBJECTS: return "VK_ERROR_TOO_MANY_OBJECTS";
        case VK_ERROR_FORMAT_NOT_SUPPORTED: return "VK_ERROR_FORMAT_NOT_SUPPORTED";
        case VK_ERROR_FRAGMENTED_POOL: return "VK_ERROR_FRAGMENTED_POOL";
        case VK_ERROR_OUT_OF_POOL_MEMORY: return "VK_ERROR_OUT_OF_POOL_MEMORY";
        case VK_ERROR_SURFACE_LOST_KHR: return "VK_ERROR_SURFACE_LOST_KHR";
        case VK_ERROR_NATIVE_WINDOW_IN_USE_KHR: return "VK_ERROR_NATIVE_WINDOW_IN_USE_KHR";
        case VK_ERROR_OUT_OF_DATE_KHR: return "VK_ERROR_OUT_OF_DATE_KHR";
        default: break;
    }
    static char other[32];
    snprintf(other, sizeof(other), "VkResult %d", (int)result);
    return other;
}

}  // namespace hw::vk
