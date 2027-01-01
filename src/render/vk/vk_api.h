#pragma once
// Vulkan without its SDK. The helper has no import of the Vulkan loader: the functions are
// fetched from the system's vulkan-1.dll (which graphics drivers install) when the Vulkan
// renderer starts, so the helper still starts, and can say why not, on a machine without it.
// The declarations come from the Khronos headers in third_party/vulkan.
#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#ifndef VK_USE_PLATFORM_WIN32_KHR
#define VK_USE_PLATFORM_WIN32_KHR
#endif
#include <windows.h>

#include <vulkan/vulkan.h>

// Every Vulkan function the renderer calls, by where it is fetched from.
#define HWVK_GLOBAL_FUNCTIONS(X) \
    X(vkCreateInstance)          \
    X(vkEnumerateInstanceVersion)

#define HWVK_INSTANCE_FUNCTIONS(X)               \
    X(vkDestroyInstance)                         \
    X(vkEnumeratePhysicalDevices)                \
    X(vkGetPhysicalDeviceProperties)             \
    X(vkGetPhysicalDeviceProperties2)            \
    X(vkGetPhysicalDeviceFeatures2)              \
    X(vkGetPhysicalDeviceQueueFamilyProperties)  \
    X(vkGetPhysicalDeviceMemoryProperties)       \
    X(vkGetPhysicalDeviceFormatProperties)       \
    X(vkEnumerateDeviceExtensionProperties)      \
    X(vkCreateDevice)                            \
    X(vkGetDeviceProcAddr)                       \
    X(vkCreateWin32SurfaceKHR)                   \
    X(vkDestroySurfaceKHR)                       \
    X(vkGetPhysicalDeviceSurfaceSupportKHR)      \
    X(vkGetPhysicalDeviceSurfaceCapabilitiesKHR) \
    X(vkGetPhysicalDeviceSurfaceFormatsKHR)      \
    X(vkGetPhysicalDeviceSurfacePresentModesKHR)

#define HWVK_DEVICE_FUNCTIONS(X)     \
    X(vkDestroyDevice)               \
    X(vkGetDeviceQueue)              \
    X(vkDeviceWaitIdle)              \
    X(vkCreateCommandPool)           \
    X(vkDestroyCommandPool)          \
    X(vkAllocateCommandBuffers)      \
    X(vkBeginCommandBuffer)          \
    X(vkEndCommandBuffer)            \
    X(vkQueueSubmit)                 \
    X(vkCreateFence)                 \
    X(vkDestroyFence)                \
    X(vkWaitForFences)               \
    X(vkResetFences)                 \
    X(vkCreateSemaphore)             \
    X(vkDestroySemaphore)            \
    X(vkCreateBuffer)                \
    X(vkDestroyBuffer)               \
    X(vkGetBufferMemoryRequirements) \
    X(vkAllocateMemory)              \
    X(vkFreeMemory)                  \
    X(vkBindBufferMemory)            \
    X(vkMapMemory)                   \
    X(vkCreateImage)                 \
    X(vkDestroyImage)                \
    X(vkGetImageMemoryRequirements)  \
    X(vkBindImageMemory)             \
    X(vkCreateImageView)             \
    X(vkDestroyImageView)            \
    X(vkCreateSampler)               \
    X(vkDestroySampler)              \
    X(vkCreateShaderModule)          \
    X(vkDestroyShaderModule)         \
    X(vkCreateDescriptorSetLayout)   \
    X(vkDestroyDescriptorSetLayout)  \
    X(vkCreatePipelineLayout)        \
    X(vkDestroyPipelineLayout)       \
    X(vkCreateDescriptorPool)        \
    X(vkDestroyDescriptorPool)       \
    X(vkResetDescriptorPool)         \
    X(vkAllocateDescriptorSets)      \
    X(vkUpdateDescriptorSets)        \
    X(vkCreateGraphicsPipelines)     \
    X(vkDestroyPipeline)             \
    X(vkCreateSwapchainKHR)          \
    X(vkDestroySwapchainKHR)         \
    X(vkGetSwapchainImagesKHR)       \
    X(vkAcquireNextImageKHR)         \
    X(vkQueuePresentKHR)             \
    X(vkCmdBeginRendering)           \
    X(vkCmdEndRendering)             \
    X(vkCmdBindPipeline)             \
    X(vkCmdBindDescriptorSets)       \
    X(vkCmdBindVertexBuffers)        \
    X(vkCmdDraw)                     \
    X(vkCreateQueryPool)             \
    X(vkDestroyQueryPool)            \
    X(vkCmdResetQueryPool)           \
    X(vkCmdWriteTimestamp)           \
    X(vkGetQueryPoolResults)         \
    X(vkCmdSetViewport)              \
    X(vkCmdSetScissor)               \
    X(vkCmdSetCullMode)              \
    X(vkCmdSetDepthTestEnable)       \
    X(vkCmdSetDepthWriteEnable)      \
    X(vkCmdSetDepthCompareOp)        \
    X(vkCmdPipelineBarrier)          \
    X(vkCmdCopyBufferToImage)        \
    X(vkCmdCopyImageToBuffer)        \
    X(vkCmdBlitImage)                \
    X(vkCmdResolveImage)             \
    X(vkCmdClearAttachments)         \
    X(vkCmdClearColorImage)

// What ray tracing needs on top (vk_rays.cpp). Fetched apart: a device opened without ray
// tracing does not have them, and the renderer works without.
#define HWVK_RAY_FUNCTIONS(X)                  \
    X(vkGetBufferDeviceAddress)                \
    X(vkCreateAccelerationStructureKHR)        \
    X(vkDestroyAccelerationStructureKHR)       \
    X(vkGetAccelerationStructureBuildSizesKHR) \
    X(vkGetAccelerationStructureDeviceAddressKHR) \
    X(vkCmdBuildAccelerationStructuresKHR)

namespace hw::vk {

#define HWVK_DECLARE(name) extern PFN_##name name;
HWVK_GLOBAL_FUNCTIONS(HWVK_DECLARE)
HWVK_INSTANCE_FUNCTIONS(HWVK_DECLARE)
HWVK_DEVICE_FUNCTIONS(HWVK_DECLARE)
HWVK_RAY_FUNCTIONS(HWVK_DECLARE)
#undef HWVK_DECLARE

// Each returns false and names what is missing when something cannot be had.
bool LoadLoader(const char** missing);                                    // vulkan-1.dll from the system folder
bool LoadInstanceFunctions(VkInstance instance, const char** missing);
bool LoadDeviceFunctions(VkDevice device, const char** missing);
bool LoadRayFunctions(VkDevice device, const char** missing);

const char* ResultName(VkResult result);   // "VK_ERROR_DEVICE_LOST" and so on, for the log

}  // namespace hw::vk
