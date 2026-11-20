// Function tables for the next layer in the chain.
#pragma once

#include <vulkan/vk_layer.h>
#include <vulkan/vulkan.h>

#define FX_INSTANCE_FUNCS(X)              \
  X(DestroyInstance)                      \
  X(GetPhysicalDeviceProperties)          \
  X(GetPhysicalDeviceMemoryProperties)    \
  X(GetPhysicalDeviceQueueFamilyProperties) \
  X(GetPhysicalDeviceFormatProperties)

#define FX_DEVICE_FUNCS(X)          \
  X(DestroyDevice)                  \
  X(GetDeviceQueue)                 \
  X(GetDeviceQueue2)                \
  X(DeviceWaitIdle)                 \
  X(CreateSwapchainKHR)             \
  X(DestroySwapchainKHR)            \
  X(GetSwapchainImagesKHR)          \
  X(QueuePresentKHR)                \
  X(QueueSubmit)                    \
  X(CreateImage)                    \
  X(DestroyImage)                   \
  X(GetImageMemoryRequirements)     \
  X(AllocateMemory)                 \
  X(FreeMemory)                     \
  X(BindImageMemory)                \
  X(CreateImageView)                \
  X(DestroyImageView)               \
  X(CreateBuffer)                   \
  X(DestroyBuffer)                  \
  X(GetBufferMemoryRequirements)    \
  X(BindBufferMemory)               \
  X(MapMemory)                      \
  X(UnmapMemory)                    \
  X(CreateSampler)                  \
  X(DestroySampler)                 \
  X(CreateDescriptorSetLayout)      \
  X(DestroyDescriptorSetLayout)     \
  X(CreatePipelineLayout)           \
  X(DestroyPipelineLayout)          \
  X(CreateShaderModule)             \
  X(DestroyShaderModule)            \
  X(CreateRenderPass)               \
  X(DestroyRenderPass)              \
  X(CreateGraphicsPipelines)        \
  X(DestroyPipeline)                \
  X(CreateFramebuffer)              \
  X(DestroyFramebuffer)             \
  X(CreateDescriptorPool)           \
  X(DestroyDescriptorPool)          \
  X(AllocateDescriptorSets)         \
  X(UpdateDescriptorSets)           \
  X(CreateCommandPool)              \
  X(DestroyCommandPool)             \
  X(AllocateCommandBuffers)         \
  X(FreeCommandBuffers)             \
  X(ResetCommandBuffer)             \
  X(BeginCommandBuffer)             \
  X(EndCommandBuffer)               \
  X(CmdPipelineBarrier)             \
  X(CmdCopyBufferToImage)           \
  X(CmdBeginRenderPass)             \
  X(CmdEndRenderPass)               \
  X(CmdBindPipeline)                \
  X(CmdBindDescriptorSets)          \
  X(CmdPushConstants)               \
  X(CmdDraw)                        \
  X(CmdResetQueryPool)              \
  X(CmdWriteTimestamp)              \
  X(CreateQueryPool)                \
  X(DestroyQueryPool)               \
  X(GetQueryPoolResults)            \
  X(CreateFence)                    \
  X(DestroyFence)                   \
  X(WaitForFences)                  \
  X(ResetFences)                    \
  X(CreateSemaphore)                \
  X(DestroySemaphore)

namespace fx {

struct InstanceDispatch {
  PFN_vkGetInstanceProcAddr GetInstanceProcAddr = nullptr;
#define FX_DECL(name) PFN_vk##name name = nullptr;
  FX_INSTANCE_FUNCS(FX_DECL)
#undef FX_DECL
};

struct DeviceDispatch {
  PFN_vkGetDeviceProcAddr GetDeviceProcAddr = nullptr;
#define FX_DECL(name) PFN_vk##name name = nullptr;
  FX_DEVICE_FUNCS(FX_DECL)
#undef FX_DECL
};

inline void load(InstanceDispatch& d, VkInstance inst, PFN_vkGetInstanceProcAddr gipa) {
  d.GetInstanceProcAddr = gipa;
#define FX_LOAD(name) d.name = reinterpret_cast<PFN_vk##name>(gipa(inst, "vk" #name));
  FX_INSTANCE_FUNCS(FX_LOAD)
#undef FX_LOAD
}

inline void load(DeviceDispatch& d, VkDevice dev, PFN_vkGetDeviceProcAddr gdpa) {
  d.GetDeviceProcAddr = gdpa;
#define FX_LOAD(name) d.name = reinterpret_cast<PFN_vk##name>(gdpa(dev, "vk" #name));
  FX_DEVICE_FUNCS(FX_LOAD)
#undef FX_LOAD
}

// Loader dispatch key: first pointer-sized word of any dispatchable handle.
template <typename T>
inline void* key(T handle) {
  return *reinterpret_cast<void**>(handle);
}

}  // namespace fx
