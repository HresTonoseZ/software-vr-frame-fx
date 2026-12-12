// Function tables for the next layer in the chain.
#pragma once

#include <vulkan/vk_layer.h>
#include <vulkan/vulkan.h>

#define FX_INSTANCE_FUNCS(X)                \
  X(DestroyInstance)                        \
  X(GetPhysicalDeviceProperties)            \
  X(GetPhysicalDeviceMemoryProperties)      \
  X(GetPhysicalDeviceQueueFamilyProperties) \
  X(GetPhysicalDeviceFormatProperties)

#define FX_DEVICE_FUNCS(X)       \
  X(DestroyDevice)               \
  X(GetDeviceQueue)              \
  X(GetDeviceQueue2)             \
  X(DeviceWaitIdle)              \
  X(CreateSwapchainKHR)          \
  X(DestroySwapchainKHR)         \
  X(GetSwapchainImagesKHR)       \
  X(QueuePresentKHR)             \
  X(QueueSubmit)                 \
  X(CreateImage)                 \
  X(DestroyImage)                \
  X(GetImageMemoryRequirements)  \
  X(AllocateMemory)              \
  X(FreeMemory)                  \
  X(BindImageMemory)             \
  X(CreateImageView)             \
  X(DestroyImageView)            \
  X(CreateBuffer)                \
  X(DestroyBuffer)               \
  X(GetBufferMemoryRequirements) \
  X(BindBufferMemory)            \
  X(MapMemory)                   \
  X(UnmapMemory)                 \
  X(CreateSampler)               \
  X(DestroySampler)              \
  X(CreateDescriptorSetLayout)   \
  X(DestroyDescriptorSetLayout)  \
  X(CreatePipelineLayout)        \
  X(DestroyPipelineLayout)       \
  X(CreateShaderModule)          \
  X(DestroyShaderModule)         \
  X(CreateRenderPass)            \
  X(DestroyRenderPass)           \
  X(CreateGraphicsPipelines)     \
  X(CreateComputePipelines)      \
  X(CmdDispatch)                 \
  X(CmdFillBuffer)               \
  X(DestroyPipeline)             \
  X(CreateFramebuffer)           \
  X(DestroyFramebuffer)          \
  X(CreateDescriptorPool)        \
  X(DestroyDescriptorPool)       \
  X(AllocateDescriptorSets)      \
  X(UpdateDescriptorSets)        \
  X(CreateCommandPool)           \
  X(DestroyCommandPool)          \
  X(AllocateCommandBuffers)      \
  X(FreeCommandBuffers)          \
  X(ResetCommandBuffer)          \
  X(BeginCommandBuffer)          \
  X(EndCommandBuffer)            \
  X(CmdPipelineBarrier)          \
  X(CmdCopyBufferToImage)        \
  X(CmdCopyImage)                \
  X(CmdCopyImageToBuffer)        \
  X(QueueWaitIdle)               \
  X(CmdBeginRenderPass)          \
  X(CmdEndRenderPass)            \
  X(CmdBindPipeline)             \
  X(CmdBindDescriptorSets)       \
  X(CmdPushConstants)            \
  X(CmdDraw)                     \
  X(CmdResetQueryPool)           \
  X(CmdWriteTimestamp)           \
  X(CreateQueryPool)             \
  X(DestroyQueryPool)            \
  X(GetQueryPoolResults)         \
  X(CreateFence)                 \
  X(DestroyFence)                \
  X(WaitForFences)               \
  X(ResetFences)                 \
  X(CreateSemaphore)             \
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
  // Core 1.2/1.3 entry points that may only exist as KHR aliases.
  PFN_vkCreateRenderPass2 CreateRenderPass2 = nullptr;
  PFN_vkCmdBeginRenderPass2 CmdBeginRenderPass2 = nullptr;
  PFN_vkCmdBeginRendering CmdBeginRendering = nullptr;
  PFN_vkCmdPipelineBarrier2 CmdPipelineBarrier2 = nullptr;
  PFN_vkQueueSubmit2 QueueSubmit2 = nullptr;
};

inline void load(InstanceDispatch& d, VkInstance inst, PFN_vkGetInstanceProcAddr gipa) {
  d.GetInstanceProcAddr = gipa;
#define FX_LOAD(name) d.name = reinterpret_cast<PFN_vk##name>(gipa(inst, "vk" #name));
  FX_INSTANCE_FUNCS(FX_LOAD)
#undef FX_LOAD
}

inline PFN_vkVoidFunction load_either(VkDevice dev, PFN_vkGetDeviceProcAddr gdpa, const char* core, const char* khr) {
  PFN_vkVoidFunction f = gdpa(dev, core);
  return f ? f : gdpa(dev, khr);
}

inline void load(DeviceDispatch& d, VkDevice dev, PFN_vkGetDeviceProcAddr gdpa) {
  d.GetDeviceProcAddr = gdpa;
#define FX_LOAD(name) d.name = reinterpret_cast<PFN_vk##name>(gdpa(dev, "vk" #name));
  FX_DEVICE_FUNCS(FX_LOAD)
#undef FX_LOAD
  d.CreateRenderPass2 = reinterpret_cast<PFN_vkCreateRenderPass2>(
      load_either(dev, gdpa, "vkCreateRenderPass2", "vkCreateRenderPass2KHR"));
  d.CmdBeginRenderPass2 = reinterpret_cast<PFN_vkCmdBeginRenderPass2>(
      load_either(dev, gdpa, "vkCmdBeginRenderPass2", "vkCmdBeginRenderPass2KHR"));
  d.CmdBeginRendering = reinterpret_cast<PFN_vkCmdBeginRendering>(
      load_either(dev, gdpa, "vkCmdBeginRendering", "vkCmdBeginRenderingKHR"));
  d.CmdPipelineBarrier2 = reinterpret_cast<PFN_vkCmdPipelineBarrier2>(
      load_either(dev, gdpa, "vkCmdPipelineBarrier2", "vkCmdPipelineBarrier2KHR"));
  d.QueueSubmit2 = reinterpret_cast<PFN_vkQueueSubmit2>(load_either(dev, gdpa, "vkQueueSubmit2", "vkQueueSubmit2KHR"));
}

// Loader dispatch key: first pointer-sized word of any dispatchable handle.
template <typename T>
inline void* key(T handle) {
  return *reinterpret_cast<void**>(handle);
}

}  // namespace fx
