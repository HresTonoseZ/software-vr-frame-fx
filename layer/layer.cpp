// VkLayer_framefx: post-processes the final frame of SteamVR's vrcompositor.
//
// How it works
//  * vkCreateSwapchainKHR: the real swapchain is created as usual, but the
//    compositor is handed "shadow" images of the same format/size instead of
//    the real ones (same approach as vkBasalt's fake swapchain images).
//  * vkQueuePresentKHR: one full-screen pass reads the shadow image and writes
//    the processed result into the real swapchain image, then presents it.
//  * Parameters and the baked colour LUT come from shared memory written by
//    framefx-overlay (see common/framefx_shm.h).
//
// Safety
//  * Only activates in processes listed in FRAMEFX_TARGETS (default
//    "vrcompositor"); everywhere else every call goes straight through.
//  * ~/.local/share/framefx/user/disable or FRAMEFX_DISABLE=1 turns it off.
//  * Crash guard: after 3 starts that did not reach ~900 presented frames,
//    the layer stays passive until ~/.local/share/framefx/logs/crashguard is removed.
//  * Any setup failure leaves that swapchain unmanaged (untouched).

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include <unistd.h>

#include "apply.h"
#include "dispatch.h"
#include "framefx_shm.h"
#include "log.h"
#include "preset.h"

#include "framefx_frag_spv.h"
#include "fullscreen_vert_spv.h"

#define FX_EXPORT extern "C" __attribute__((visibility("default")))

namespace fx {

constexpr uint32_t kRing = 8;
constexpr uint64_t kGuardResetFrames = 900;
constexpr int kGuardMaxStarts = 3;

struct PushConstants {
  int32_t width, height;
  int32_t eyes;
  uint32_t flags;
  float sharpen, anti_halo, center_weight, deband, dither;
};

struct InstanceData {
  VkInstance instance = VK_NULL_HANDLE;
  InstanceDispatch d;
};

struct Slot {
  VkImage real = VK_NULL_HANDLE;
  VkImage shadow = VK_NULL_HANDLE;
  VkDeviceMemory shadow_mem = VK_NULL_HANDLE;
  VkImageView shadow_view = VK_NULL_HANDLE;
  VkImageView real_view = VK_NULL_HANDLE;
  VkFramebuffer fb = VK_NULL_HANDLE;
  VkDescriptorSet ds = VK_NULL_HANDLE;
  VkSemaphore done = VK_NULL_HANDLE;
  VkCommandBuffer cmd = VK_NULL_HANDLE;

  VkImage lut = VK_NULL_HANDLE;
  VkDeviceMemory lut_mem = VK_NULL_HANDLE;
  VkImageView lut_view = VK_NULL_HANDLE;
  VkBuffer staging = VK_NULL_HANDLE;
  VkDeviceMemory staging_mem = VK_NULL_HANDLE;
  void* staging_ptr = nullptr;

  // std140 FxUser block: vec4 header + vec4 p[16].
  VkBuffer ubo = VK_NULL_HANDLE;
  VkDeviceMemory ubo_mem = VK_NULL_HANDLE;
  void* ubo_ptr = nullptr;
  uint32_t lut_gen = 0;
  bool lut_upload = true;   // staging holds data the image does not have yet
  bool lut_ready = false;   // image is in SHADER_READ_ONLY_OPTIMAL

  int ring_idx = -1;
  uint64_t ring_gen = 0;
};

struct Swapchain {
  VkSwapchainKHR handle = VK_NULL_HANDLE;
  VkFormat format = VK_FORMAT_UNDEFINED;
  VkExtent2D extent{};
  int eyes = 1;
  bool src_linear = false, dst_linear = false;
  VkRenderPass rp = VK_NULL_HANDLE;
  VkPipeline pipe = VK_NULL_HANDLE;
  VkDescriptorPool dpool = VK_NULL_HANDLE;
  std::vector<Slot> slots;
};

constexpr VkDeviceSize kUboBytes = 16 * (1 + framefx::kMaxUserParams / 4);

struct RingEntry {
  VkFence fence = VK_NULL_HANDLE;
  uint64_t gen = 1;
  bool submitted = false;
  bool timed = false;
};

struct DeviceData {
  VkDevice device = VK_NULL_HANDLE;
  VkPhysicalDevice phys = VK_NULL_HANDLE;
  InstanceData* inst = nullptr;
  DeviceDispatch d;
  PFN_vkSetDeviceLoaderData set_loader_data = nullptr;
  bool active = false;

  std::mutex mtx;
  std::unordered_map<VkQueue, uint32_t> queue_family;
  std::vector<VkQueueFamilyProperties> families;
  VkPhysicalDeviceMemoryProperties mem{};
  VkPhysicalDeviceProperties props{};
  std::unordered_map<VkSwapchainKHR, std::unique_ptr<Swapchain>> swapchains;

  bool shared_ready = false;
  VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
  VkPipelineLayout layout = VK_NULL_HANDLE;
  VkShaderModule vs = VK_NULL_HANDLE, fs = VK_NULL_HANDLE;
  VkSampler src_sampler = VK_NULL_HANDLE, lut_sampler = VK_NULL_HANDLE;
  VkQueryPool queries = VK_NULL_HANDLE;
  VkCommandPool pool = VK_NULL_HANDLE;
  uint32_t pool_family = UINT32_MAX;
  RingEntry ring[kRing];
  uint32_t ring_next = 0;

  // Custom shader chain from the overlay (fs is the built-in one).
  VkShaderModule custom_fs = VK_NULL_HANDLE;
  uint32_t spv_gen = 0;
  uint32_t shader_status = framefx::kShaderBuiltin;
  std::vector<uint32_t> spv_buf;

  framefx::Params params{};
  float gpu_ms = 0;
  uint64_t frames = 0;
  uint64_t last_stats_ns = 0;
  bool warned_queue = false;
};

// ---------------------------------------------------------------- globals --

static std::mutex g_mtx;
static std::unordered_map<void*, std::unique_ptr<InstanceData>> g_instances;
static std::unordered_map<void*, std::unique_ptr<DeviceData>> g_devices;
static framefx::Shm* g_shm = nullptr;
static uint64_t g_start_ns = 0;
static bool g_process_checked = false;
static bool g_process_active = false;  // decided once per process

static InstanceData* get_instance(void* k) {
  std::lock_guard<std::mutex> l(g_mtx);
  auto it = g_instances.find(k);
  return it == g_instances.end() ? nullptr : it->second.get();
}

static DeviceData* get_device(void* k) {
  std::lock_guard<std::mutex> l(g_mtx);
  auto it = g_devices.find(k);
  return it == g_devices.end() ? nullptr : it->second.get();
}

// ------------------------------------------------------ process decisions --

static std::string process_name() {
  std::ifstream f("/proc/self/comm");
  std::string s;
  std::getline(f, s);
  return s;
}

static bool is_target_process(const std::string& comm) {
  if (const char* force = std::getenv("FRAMEFX_FORCE"); force && *force == '1') return true;
  const char* env = std::getenv("FRAMEFX_TARGETS");
  std::string list = (env && *env) ? env : "vrcompositor";
  size_t start = 0;
  while (start <= list.size()) {
    size_t end = list.find(',', start);
    if (end == std::string::npos) end = list.size();
    if (list.compare(start, end - start, comm) == 0) return true;
    start = end + 1;
  }
  return false;
}

static std::string guard_path() { return framefx::log_dir() + "/crashguard"; }

static int read_guard() {
  std::ifstream f(guard_path());
  int n = 0;
  if (f) f >> n;
  return n;
}

static void write_guard(int n) {
  framefx::make_dirs(framefx::log_dir());
  std::ofstream f(guard_path(), std::ios::trunc);
  f << n << "\n";
}

static void write_status(uint32_t status) {
  if (!g_shm) return;
  framefx::Stats st;
  framefx::seq_read(g_shm->stats, st);
  st.status = status;
  st.update_ns = framefx::monotonic_ns();
  framefx::seq_write(g_shm->stats, st);
}

// Called with g_mtx NOT held. Decides once whether this process gets processing.
static bool decide_process_active() {
  std::lock_guard<std::mutex> l(g_mtx);
  if (g_process_checked) return g_process_active;
  g_process_checked = true;

  const std::string comm = process_name();
  if (!is_target_process(comm)) return false;  // silent: most processes are not ours

  log_msg("attached to process '%s'", comm.c_str());
  g_shm = framefx::shm_open_or_create(framefx::shm_init_from_saved_state, nullptr);
  if (!g_shm) {
    log_msg("cannot map shared state (errno %d); staying passive", errno);
    return false;
  }
  if (access(framefx::kill_switch_file().c_str(), F_OK) == 0) {
    log_msg("kill switch %s present; staying passive", framefx::kill_switch_file().c_str());
    write_status(framefx::kLayerPassthrough);
    return false;
  }
  const int starts = read_guard();
  if (starts >= kGuardMaxStarts) {
    log_msg("crash guard: %d unfinished starts; staying passive. Remove %s to retry.", starts,
         guard_path().c_str());
    write_status(framefx::kLayerPassthrough);
    return false;
  }
  write_guard(starts + 1);
  g_start_ns = framefx::monotonic_ns();
  g_process_active = true;
  return true;
}

// ----------------------------------------------------------------- helpers --

static int32_t find_memory(DeviceData* dv, uint32_t bits, VkMemoryPropertyFlags want) {
  for (uint32_t i = 0; i < dv->mem.memoryTypeCount; ++i)
    if ((bits & (1u << i)) && (dv->mem.memoryTypes[i].propertyFlags & want) == want) return int32_t(i);
  return -1;
}

static bool is_srgb(VkFormat f) {
  return f == VK_FORMAT_B8G8R8A8_SRGB || f == VK_FORMAT_R8G8B8A8_SRGB ||
         f == VK_FORMAT_A8B8G8R8_SRGB_PACK32;
}

static VkFormat unorm_alias(VkFormat f) {
  switch (f) {
    case VK_FORMAT_B8G8R8A8_SRGB: return VK_FORMAT_B8G8R8A8_UNORM;
    case VK_FORMAT_R8G8B8A8_SRGB: return VK_FORMAT_R8G8B8A8_UNORM;
    case VK_FORMAT_A8B8G8R8_SRGB_PACK32: return VK_FORMAT_A8B8G8R8_UNORM_PACK32;
    default: return f;
  }
}

static bool is_float(VkFormat f) {
  return f == VK_FORMAT_R16G16B16A16_SFLOAT || f == VK_FORMAT_B10G11R11_UFLOAT_PACK32 ||
         f == VK_FORMAT_R32G32B32A32_SFLOAT;
}

#define FX_CHECK(expr)                                         \
  do {                                                         \
    VkResult r_ = (expr);                                      \
    if (r_ != VK_SUCCESS) {                                    \
      log_msg("%s failed: %d (%s:%d)", #expr, r_, __FILE__, __LINE__); \
      return false;                                            \
    }                                                          \
  } while (0)

static void destroy_shared(DeviceData* dv);

static bool create_shared_impl(DeviceData* dv) {
  auto& d = dv->d;

  VkShaderModuleCreateInfo smi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
  smi.codeSize = sizeof(kFullscreenVertSpv);
  smi.pCode = kFullscreenVertSpv;
  FX_CHECK(d.CreateShaderModule(dv->device, &smi, nullptr, &dv->vs));
  smi.codeSize = sizeof(kFramefxFragSpv);
  smi.pCode = kFramefxFragSpv;
  FX_CHECK(d.CreateShaderModule(dv->device, &smi, nullptr, &dv->fs));

  VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
  si.magFilter = si.minFilter = VK_FILTER_NEAREST;
  si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
  si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  si.maxLod = 0.0f;
  FX_CHECK(d.CreateSampler(dv->device, &si, nullptr, &dv->src_sampler));
  si.magFilter = si.minFilter = VK_FILTER_LINEAR;
  FX_CHECK(d.CreateSampler(dv->device, &si, nullptr, &dv->lut_sampler));

  VkDescriptorSetLayoutBinding b[3]{};
  for (uint32_t i = 0; i < 3; ++i) {
    b[i].binding = i;
    b[i].descriptorType = i < 2 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    b[i].descriptorCount = 1;
    b[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
  }
  VkDescriptorSetLayoutCreateInfo dli{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
  dli.bindingCount = 3;
  dli.pBindings = b;
  FX_CHECK(d.CreateDescriptorSetLayout(dv->device, &dli, nullptr, &dv->dsl));

  VkPushConstantRange pcr{VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(PushConstants)};
  VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
  pli.setLayoutCount = 1;
  pli.pSetLayouts = &dv->dsl;
  pli.pushConstantRangeCount = 1;
  pli.pPushConstantRanges = &pcr;
  FX_CHECK(d.CreatePipelineLayout(dv->device, &pli, nullptr, &dv->layout));

  VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
  for (auto& e : dv->ring) FX_CHECK(d.CreateFence(dv->device, &fi, nullptr, &e.fence));

  if (dv->props.limits.timestampPeriod > 0.0f) {
    VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    qi.queryType = VK_QUERY_TYPE_TIMESTAMP;
    qi.queryCount = kRing * 2;
    if (d.CreateQueryPool(dv->device, &qi, nullptr, &dv->queries) != VK_SUCCESS) dv->queries = VK_NULL_HANDLE;
  }
  return true;
}

static bool create_shared(DeviceData* dv) {
  if (dv->shared_ready) return true;
  if (!create_shared_impl(dv)) {
    destroy_shared(dv);  // release whatever was created before the failure
    return false;
  }
  dv->shared_ready = true;
  return true;
}

// Safe on partially created state; leaves every handle null.
static void destroy_shared(DeviceData* dv) {
  auto& d = dv->d;
  VkDevice dev = dv->device;
  if (dv->pool) d.DestroyCommandPool(dev, dv->pool, nullptr);
  if (dv->queries) d.DestroyQueryPool(dev, dv->queries, nullptr);
  for (auto& e : dv->ring) {
    if (e.fence) d.DestroyFence(dev, e.fence, nullptr);
    e = RingEntry{};
  }
  if (dv->layout) d.DestroyPipelineLayout(dev, dv->layout, nullptr);
  if (dv->dsl) d.DestroyDescriptorSetLayout(dev, dv->dsl, nullptr);
  if (dv->src_sampler) d.DestroySampler(dev, dv->src_sampler, nullptr);
  if (dv->lut_sampler) d.DestroySampler(dev, dv->lut_sampler, nullptr);
  if (dv->vs) d.DestroyShaderModule(dev, dv->vs, nullptr);
  if (dv->fs) d.DestroyShaderModule(dev, dv->fs, nullptr);
  if (dv->custom_fs) d.DestroyShaderModule(dev, dv->custom_fs, nullptr);
  dv->custom_fs = VK_NULL_HANDLE;
  dv->pool = VK_NULL_HANDLE;
  dv->pool_family = UINT32_MAX;
  dv->queries = VK_NULL_HANDLE;
  dv->layout = VK_NULL_HANDLE;
  dv->dsl = VK_NULL_HANDLE;
  dv->src_sampler = dv->lut_sampler = VK_NULL_HANDLE;
  dv->vs = dv->fs = VK_NULL_HANDLE;
  dv->ring_next = 0;
  dv->shared_ready = false;
}

static void destroy_swapchain_data(DeviceData* dv, Swapchain& sc) {
  auto& d = dv->d;
  VkDevice dev = dv->device;
  for (Slot& s : sc.slots) {
    if (s.cmd && dv->pool) d.FreeCommandBuffers(dev, dv->pool, 1, &s.cmd);
    if (s.done) d.DestroySemaphore(dev, s.done, nullptr);
    if (s.fb) d.DestroyFramebuffer(dev, s.fb, nullptr);
    if (s.real_view) d.DestroyImageView(dev, s.real_view, nullptr);
    if (s.shadow_view) d.DestroyImageView(dev, s.shadow_view, nullptr);
    if (s.shadow) d.DestroyImage(dev, s.shadow, nullptr);
    if (s.shadow_mem) d.FreeMemory(dev, s.shadow_mem, nullptr);
    if (s.lut_view) d.DestroyImageView(dev, s.lut_view, nullptr);
    if (s.lut) d.DestroyImage(dev, s.lut, nullptr);
    if (s.lut_mem) d.FreeMemory(dev, s.lut_mem, nullptr);
    if (s.staging_ptr) d.UnmapMemory(dev, s.staging_mem);
    if (s.staging) d.DestroyBuffer(dev, s.staging, nullptr);
    if (s.staging_mem) d.FreeMemory(dev, s.staging_mem, nullptr);
    if (s.ubo_ptr) d.UnmapMemory(dev, s.ubo_mem);
    if (s.ubo) d.DestroyBuffer(dev, s.ubo, nullptr);
    if (s.ubo_mem) d.FreeMemory(dev, s.ubo_mem, nullptr);
  }
  sc.slots.clear();
  if (sc.dpool) d.DestroyDescriptorPool(dev, sc.dpool, nullptr);
  if (sc.pipe) d.DestroyPipeline(dev, sc.pipe, nullptr);
  if (sc.rp) d.DestroyRenderPass(dev, sc.rp, nullptr);
  sc.dpool = VK_NULL_HANDLE;
  sc.pipe = VK_NULL_HANDLE;
  sc.rp = VK_NULL_HANDLE;
}

static bool create_render_pass(DeviceData* dv, Swapchain& sc) {
  auto& d = dv->d;
  VkAttachmentDescription att{};
  att.format = sc.format;
  att.samples = VK_SAMPLE_COUNT_1_BIT;
  att.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;  // every pixel is written
  att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
  att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
  att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
  att.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  att.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
  VkAttachmentReference ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
  VkSubpassDescription sub{};
  sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
  sub.colorAttachmentCount = 1;
  sub.pColorAttachments = &ref;
  VkSubpassDependency dep{};
  dep.srcSubpass = VK_SUBPASS_EXTERNAL;
  dep.dstSubpass = 0;
  dep.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
  dep.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
  dep.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
  VkRenderPassCreateInfo rpi{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
  rpi.attachmentCount = 1;
  rpi.pAttachments = &att;
  rpi.subpassCount = 1;
  rpi.pSubpasses = &sub;
  rpi.dependencyCount = 1;
  rpi.pDependencies = &dep;
  FX_CHECK(d.CreateRenderPass(dv->device, &rpi, nullptr, &sc.rp));
  return true;
}

// Creates sc.pipe with fragment shader `fs` (built-in or custom chain).
static bool create_pipeline(DeviceData* dv, Swapchain& sc, VkShaderModule fs) {
  auto& d = dv->d;
  struct Spec {
    VkBool32 src_linear, dst_linear;
    int32_t lut_size;
  } spec{sc.src_linear ? VK_TRUE : VK_FALSE, sc.dst_linear ? VK_TRUE : VK_FALSE, framefx::kLutSize};
  VkSpecializationMapEntry me[3] = {{0, offsetof(Spec, src_linear), sizeof(VkBool32)},
                                    {1, offsetof(Spec, dst_linear), sizeof(VkBool32)},
                                    {2, offsetof(Spec, lut_size), sizeof(int32_t)}};
  VkSpecializationInfo spi{3, me, sizeof(spec), &spec};

  VkPipelineShaderStageCreateInfo st[2]{};
  st[0].sType = st[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
  st[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
  st[0].module = dv->vs;
  st[0].pName = "main";
  st[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
  st[1].module = fs;
  st[1].pName = "main";
  st[1].pSpecializationInfo = &spi;

  VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
  VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
  ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
  VkViewport vp{0, 0, float(sc.extent.width), float(sc.extent.height), 0, 1};
  VkRect2D scissor{{0, 0}, sc.extent};
  VkPipelineViewportStateCreateInfo vps{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
  vps.viewportCount = 1;
  vps.pViewports = &vp;
  vps.scissorCount = 1;
  vps.pScissors = &scissor;
  VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
  rs.polygonMode = VK_POLYGON_MODE_FILL;
  rs.cullMode = VK_CULL_MODE_NONE;
  rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
  rs.lineWidth = 1.0f;
  VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
  ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
  VkPipelineColorBlendAttachmentState cba{};
  cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT |
                       VK_COLOR_COMPONENT_A_BIT;
  VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
  cb.attachmentCount = 1;
  cb.pAttachments = &cba;

  VkGraphicsPipelineCreateInfo gpi{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
  gpi.stageCount = 2;
  gpi.pStages = st;
  gpi.pVertexInputState = &vi;
  gpi.pInputAssemblyState = &ia;
  gpi.pViewportState = &vps;
  gpi.pRasterizationState = &rs;
  gpi.pMultisampleState = &ms;
  gpi.pColorBlendState = &cb;
  gpi.layout = dv->layout;
  gpi.renderPass = sc.rp;
  FX_CHECK(d.CreateGraphicsPipelines(dv->device, VK_NULL_HANDLE, 1, &gpi, nullptr, &sc.pipe));
  return true;
}

static bool create_image_memory(DeviceData* dv, VkImage img, VkDeviceMemory* mem) {
  VkMemoryRequirements req;
  dv->d.GetImageMemoryRequirements(dv->device, img, &req);
  int32_t type = find_memory(dv, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
  if (type < 0) type = find_memory(dv, req.memoryTypeBits, 0);
  if (type < 0) {
    log_msg("no memory type for image");
    return false;
  }
  VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  ai.allocationSize = req.size;
  ai.memoryTypeIndex = uint32_t(type);
  FX_CHECK(dv->d.AllocateMemory(dv->device, &ai, nullptr, mem));
  FX_CHECK(dv->d.BindImageMemory(dv->device, img, *mem, 0));
  return true;
}

// Persistently mapped host-visible, coherent buffer.
static bool create_host_buffer(DeviceData* dv, VkDeviceSize size, VkBufferUsageFlags usage, VkBuffer* buf,
                               VkDeviceMemory* mem, void** ptr) {
  auto& d = dv->d;
  VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
  bi.size = size;
  bi.usage = usage;
  bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  FX_CHECK(d.CreateBuffer(dv->device, &bi, nullptr, buf));
  VkMemoryRequirements req;
  d.GetBufferMemoryRequirements(dv->device, *buf, &req);
  const int32_t type = find_memory(dv, req.memoryTypeBits,
                                   VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
  if (type < 0) {
    log_msg("no host-visible coherent memory type");
    return false;
  }
  VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  ai.allocationSize = req.size;
  ai.memoryTypeIndex = uint32_t(type);
  FX_CHECK(d.AllocateMemory(dv->device, &ai, nullptr, mem));
  FX_CHECK(d.BindBufferMemory(dv->device, *buf, *mem, 0));
  FX_CHECK(d.MapMemory(dv->device, *mem, 0, VK_WHOLE_SIZE, 0, ptr));
  return true;
}

static bool create_slot(DeviceData* dv, Swapchain& sc, const VkSwapchainCreateInfoKHR& ci, Slot& s,
                        VkFormat src_view_format, const uint16_t* identity_lut) {
  auto& d = dv->d;
  VkDevice dev = dv->device;

  // Shadow image the compositor renders into.
  const bool mutable_fmt = src_view_format != sc.format ||
                           (ci.flags & VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR);
  std::vector<VkFormat> view_formats;
  if (mutable_fmt) {
    for (const VkBaseInStructure* p = static_cast<const VkBaseInStructure*>(ci.pNext); p; p = p->pNext)
      if (p->sType == VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO) {
        auto* fl = reinterpret_cast<const VkImageFormatListCreateInfo*>(p);
        view_formats.assign(fl->pViewFormats, fl->pViewFormats + fl->viewFormatCount);
      }
    for (VkFormat f : {sc.format, src_view_format})
      if (std::find(view_formats.begin(), view_formats.end(), f) == view_formats.end()) view_formats.push_back(f);
  }
  VkImageFormatListCreateInfo fl{VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO};
  fl.viewFormatCount = uint32_t(view_formats.size());
  fl.pViewFormats = view_formats.data();

  VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  ii.pNext = mutable_fmt ? &fl : nullptr;
  ii.flags = mutable_fmt ? VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT : 0;
  ii.imageType = VK_IMAGE_TYPE_2D;
  ii.format = sc.format;
  ii.extent = {sc.extent.width, sc.extent.height, 1};
  ii.mipLevels = 1;
  ii.arrayLayers = 1;
  ii.samples = VK_SAMPLE_COUNT_1_BIT;
  ii.tiling = VK_IMAGE_TILING_OPTIMAL;
  ii.usage = ci.imageUsage | VK_IMAGE_USAGE_SAMPLED_BIT;
  ii.sharingMode = ci.imageSharingMode;
  ii.queueFamilyIndexCount = ci.imageSharingMode == VK_SHARING_MODE_CONCURRENT ? ci.queueFamilyIndexCount : 0;
  ii.pQueueFamilyIndices = ci.imageSharingMode == VK_SHARING_MODE_CONCURRENT ? ci.pQueueFamilyIndices : nullptr;
  ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  FX_CHECK(d.CreateImage(dev, &ii, nullptr, &s.shadow));
  if (!create_image_memory(dv, s.shadow, &s.shadow_mem)) return false;

  VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
  vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
  vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  vi.image = s.shadow;
  vi.format = src_view_format;
  FX_CHECK(d.CreateImageView(dev, &vi, nullptr, &s.shadow_view));
  vi.image = s.real;
  vi.format = sc.format;
  FX_CHECK(d.CreateImageView(dev, &vi, nullptr, &s.real_view));

  VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
  fi.renderPass = sc.rp;
  fi.attachmentCount = 1;
  fi.pAttachments = &s.real_view;
  fi.width = sc.extent.width;
  fi.height = sc.extent.height;
  fi.layers = 1;
  FX_CHECK(d.CreateFramebuffer(dev, &fi, nullptr, &s.fb));

  // Per-slot LUT texture + staging, so updating it never races a frame in flight.
  VkImageCreateInfo li{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  li.imageType = VK_IMAGE_TYPE_3D;
  li.format = VK_FORMAT_R16G16B16A16_SFLOAT;
  li.extent = {uint32_t(framefx::kLutSize), uint32_t(framefx::kLutSize), uint32_t(framefx::kLutSize)};
  li.mipLevels = 1;
  li.arrayLayers = 1;
  li.samples = VK_SAMPLE_COUNT_1_BIT;
  li.tiling = VK_IMAGE_TILING_OPTIMAL;
  li.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  li.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  li.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  FX_CHECK(d.CreateImage(dev, &li, nullptr, &s.lut));
  if (!create_image_memory(dv, s.lut, &s.lut_mem)) return false;
  VkImageViewCreateInfo lvi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
  lvi.image = s.lut;
  lvi.viewType = VK_IMAGE_VIEW_TYPE_3D;
  lvi.format = li.format;
  lvi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  FX_CHECK(d.CreateImageView(dev, &lvi, nullptr, &s.lut_view));

  const VkDeviceSize lut_bytes = framefx::kLutTexels * 4 * sizeof(uint16_t);
  if (!create_host_buffer(dv, lut_bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &s.staging, &s.staging_mem, &s.staging_ptr))
    return false;
  std::memcpy(s.staging_ptr, identity_lut, size_t(lut_bytes));
  if (!create_host_buffer(dv, kUboBytes, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, &s.ubo, &s.ubo_mem, &s.ubo_ptr))
    return false;
  std::memset(s.ubo_ptr, 0, size_t(kUboBytes));
  s.lut_gen = 0;
  s.lut_upload = true;
  framefx::lut_read_if_new(g_shm, s.lut_gen, static_cast<uint16_t*>(s.staging_ptr));

  VkDescriptorSetAllocateInfo dai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
  dai.descriptorPool = sc.dpool;
  dai.descriptorSetCount = 1;
  dai.pSetLayouts = &dv->dsl;
  FX_CHECK(d.AllocateDescriptorSets(dev, &dai, &s.ds));
  VkDescriptorImageInfo img[2] = {
      {dv->src_sampler, s.shadow_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
      {dv->lut_sampler, s.lut_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}};
  VkDescriptorBufferInfo ubo_info{s.ubo, 0, kUboBytes};
  VkWriteDescriptorSet w[3]{};
  for (uint32_t i = 0; i < 3; ++i) {
    w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    w[i].dstSet = s.ds;
    w[i].dstBinding = i;
    w[i].descriptorCount = 1;
    if (i < 2) {
      w[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
      w[i].pImageInfo = &img[i];
    } else {
      w[i].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
      w[i].pBufferInfo = &ubo_info;
    }
  }
  d.UpdateDescriptorSets(dev, 3, w, 0, nullptr);

  VkSemaphoreCreateInfo smi{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
  FX_CHECK(d.CreateSemaphore(dev, &smi, nullptr, &s.done));
  return true;
}

static bool build_swapchain(DeviceData* dv, Swapchain& sc, const VkSwapchainCreateInfoKHR& ci,
                            const std::vector<VkImage>& real) {
  if (!create_shared(dv)) return false;

  const VkFormat src_view = unorm_alias(sc.format);
  VkFormatProperties fp{};
  dv->inst->d.GetPhysicalDeviceFormatProperties(dv->phys, src_view, &fp);
  if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT)) {
    log_msg("format %d cannot be sampled; leaving swapchain untouched", int(src_view));
    return false;
  }
  sc.src_linear = is_float(sc.format) || is_srgb(src_view);
  sc.dst_linear = is_float(sc.format) || is_srgb(sc.format);
  if (!create_render_pass(dv, sc)) return false;
  bool pipe_ok = false;
  if (dv->custom_fs) {
    pipe_ok = create_pipeline(dv, sc, dv->custom_fs);
    if (!pipe_ok) log_msg("custom shader pipeline failed for new swapchain; using built-in");
  }
  if (!pipe_ok && !create_pipeline(dv, sc, dv->fs)) return false;

  const uint32_t n = uint32_t(real.size());
  VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2 * n},
                                {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, n}};
  VkDescriptorPoolCreateInfo dpi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
  dpi.maxSets = n;
  dpi.poolSizeCount = 2;
  dpi.pPoolSizes = ps;
  FX_CHECK(dv->d.CreateDescriptorPool(dv->device, &dpi, nullptr, &sc.dpool));

  std::unique_ptr<uint16_t[]> identity(new uint16_t[framefx::kLutTexels * 4]);
  framefx::bake_lut(framefx::Preset{}, nullptr, identity.get());

  sc.slots.resize(n);
  for (uint32_t i = 0; i < n; ++i) {
    sc.slots[i].real = real[i];
    if (!create_slot(dv, sc, ci, sc.slots[i], src_view, identity.get())) return false;
  }

  const char* eyes_env = std::getenv("FRAMEFX_EYES");
  if (eyes_env && (*eyes_env == '1' || *eyes_env == '2'))
    sc.eyes = *eyes_env - '0';
  else
    sc.eyes = sc.extent.width * 10 >= sc.extent.height * 18 ? 2 : 1;

  log_msg("managing swapchain %ux%u format %d (%u images, eyes=%d, src_linear=%d dst_linear=%d)",
       sc.extent.width, sc.extent.height, int(sc.format), n, sc.eyes, int(sc.src_linear), int(sc.dst_linear));
  return true;
}

// Waits for every command buffer this layer submitted. Only our own work can
// reference our pipelines and command buffers, and unlike vkDeviceWaitIdle
// this needs no synchronisation with the compositor's other queues.
static void wait_our_work(DeviceData* dv) {
  for (RingEntry& e : dv->ring)
    if (e.submitted) dv->d.WaitForFences(dv->device, 1, &e.fence, VK_TRUE, UINT64_MAX);
}

static bool ensure_pool(DeviceData* dv, uint32_t family) {
  if (dv->pool && dv->pool_family == family) return true;
  if (dv->pool) {
    wait_our_work(dv);
    for (auto& kv : dv->swapchains)
      for (Slot& s : kv.second->slots)
        if (s.cmd) {
          dv->d.FreeCommandBuffers(dv->device, dv->pool, 1, &s.cmd);
          s.cmd = VK_NULL_HANDLE;
        }
    dv->d.DestroyCommandPool(dv->device, dv->pool, nullptr);
    dv->pool = VK_NULL_HANDLE;
  }
  VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
  pi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
  pi.queueFamilyIndex = family;
  FX_CHECK(dv->d.CreateCommandPool(dv->device, &pi, nullptr, &dv->pool));
  dv->pool_family = family;
  return true;
}

static bool ensure_cmd(DeviceData* dv, Slot& s) {
  if (s.cmd) return true;
  VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
  ai.commandPool = dv->pool;
  ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
  ai.commandBufferCount = 1;
  FX_CHECK(dv->d.AllocateCommandBuffers(dv->device, &ai, &s.cmd));
  if (dv->set_loader_data) dv->set_loader_data(dv->device, s.cmd);
  return true;
}

static void image_barrier(DeviceData* dv, VkCommandBuffer cmd, VkImage img, VkImageLayout from, VkImageLayout to,
                          VkPipelineStageFlags src_stage, VkAccessFlags src_access, VkPipelineStageFlags dst_stage,
                          VkAccessFlags dst_access) {
  VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
  b.srcAccessMask = src_access;
  b.dstAccessMask = dst_access;
  b.oldLayout = from;
  b.newLayout = to;
  b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  b.image = img;
  b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  dv->d.CmdPipelineBarrier(cmd, src_stage, dst_stage, 0, 0, nullptr, 0, nullptr, 1, &b);
}

static bool record(DeviceData* dv, Swapchain& sc, Slot& s, bool first, bool last, uint32_t ring_idx, bool timed) {
  auto& d = dv->d;
  VkCommandBuffer cmd = s.cmd;
  FX_CHECK(d.ResetCommandBuffer(cmd, 0));
  VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  FX_CHECK(d.BeginCommandBuffer(cmd, &bi));

  if (first && timed) {
    d.CmdResetQueryPool(cmd, dv->queries, ring_idx * 2, 2);
    d.CmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, dv->queries, ring_idx * 2);
  }

  if (s.lut_upload) {
    image_barrier(dv, cmd, s.lut, s.lut_ready ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED,
                  VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0,
                  VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {uint32_t(framefx::kLutSize), uint32_t(framefx::kLutSize), uint32_t(framefx::kLutSize)};
    d.CmdCopyBufferToImage(cmd, s.staging, s.lut, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    image_barrier(dv, cmd, s.lut, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                  VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                  VK_ACCESS_SHADER_READ_BIT);
    s.lut_upload = false;
    s.lut_ready = true;
  }

  // The compositor left the shadow image in PRESENT_SRC (it thinks it presented it).
  image_barrier(dv, cmd, s.shadow, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);

  VkRenderPassBeginInfo rbi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
  rbi.renderPass = sc.rp;
  rbi.framebuffer = s.fb;
  rbi.renderArea = {{0, 0}, sc.extent};
  d.CmdBeginRenderPass(cmd, &rbi, VK_SUBPASS_CONTENTS_INLINE);
  d.CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, sc.pipe);
  d.CmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, dv->layout, 0, 1, &s.ds, 0, nullptr);
  const framefx::Params& p = dv->params;
  // Slot fence was waited before recording, so the GPU is not reading this UBO.
  float* u = static_cast<float*>(s.ubo_ptr);
  u[0] = float(double(framefx::monotonic_ns() - g_start_ns) / 1e9);
  u[1] = float(dv->frames % 16777216u);
  u[2] = u[3] = 0.0f;
  std::memcpy(u + 4, p.user, sizeof(p.user));

  PushConstants pc{int32_t(sc.extent.width), int32_t(sc.extent.height), sc.eyes, p.flags, p.sharpen_strength,
                   p.sharpen_anti_halo, p.sharpen_center_weight, p.deband_strength, p.dither};
  d.CmdPushConstants(cmd, dv->layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pc), &pc);
  d.CmdDraw(cmd, 3, 1, 0, 0);
  d.CmdEndRenderPass(cmd);

  // Hand the shadow image back in the layout the compositor expects.
  image_barrier(dv, cmd, s.shadow, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0);

  if (last && timed)
    d.CmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, dv->queries, ring_idx * 2 + 1);
  FX_CHECK(d.EndCommandBuffer(cmd));
  return true;
}

// Waits for the oldest ring entry, harvests its timing, and makes it reusable.
static uint32_t next_ring_entry(DeviceData* dv) {
  const uint32_t idx = dv->ring_next;
  dv->ring_next = (dv->ring_next + 1) % kRing;
  RingEntry& e = dv->ring[idx];
  if (e.submitted) {
    dv->d.WaitForFences(dv->device, 1, &e.fence, VK_TRUE, UINT64_MAX);
    if (e.timed) {
      uint64_t ts[2] = {0, 0};
      if (dv->d.GetQueryPoolResults(dv->device, dv->queries, idx * 2, 2, sizeof(ts), ts, sizeof(uint64_t),
                                    VK_QUERY_RESULT_64_BIT) == VK_SUCCESS &&
          ts[1] > ts[0]) {
        const float ms = float(double(ts[1] - ts[0]) * dv->props.limits.timestampPeriod / 1.0e6);
        dv->gpu_ms = dv->gpu_ms == 0.0f ? ms : dv->gpu_ms * 0.95f + ms * 0.05f;
      }
    }
    dv->d.ResetFences(dv->device, 1, &e.fence);
    e.submitted = false;
    e.gen += 1;
  }
  return idx;
}

// Switches every managed swapchain to the shader in dv->spv_buf (empty = built-in).
// A chain that fails to load leaves the built-in shader running.
static void apply_custom_shader(DeviceData* dv) {
  auto& d = dv->d;
  wait_our_work(dv);  // old pipelines may still be in use by our frames in flight

  const std::vector<uint32_t>& w = dv->spv_buf;
  VkShaderModule fresh = VK_NULL_HANDLE;
  bool rejected = false;
  if (!w.empty()) {
    if (w.size() < 5 || w[0] != 0x07230203u) {
      log_msg("custom shader rejected: not SPIR-V");
      rejected = true;
    } else {
      VkShaderModuleCreateInfo smi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
      smi.codeSize = w.size() * sizeof(uint32_t);
      smi.pCode = w.data();
      if (d.CreateShaderModule(dv->device, &smi, nullptr, &fresh) != VK_SUCCESS) {
        log_msg("custom shader rejected: vkCreateShaderModule failed");
        fresh = VK_NULL_HANDLE;
        rejected = true;
      }
    }
  }

  auto rebuild_all = [&](VkShaderModule fs) {
    for (auto& kv : dv->swapchains) {
      Swapchain& sc = *kv.second;
      VkPipeline old = sc.pipe;
      sc.pipe = VK_NULL_HANDLE;
      if (!create_pipeline(dv, sc, fs)) {
        sc.pipe = old;
        return false;
      }
      if (old) d.DestroyPipeline(dv->device, old, nullptr);
    }
    return true;
  };

  if (fresh && !rebuild_all(fresh)) {
    log_msg("custom shader rejected: pipeline creation failed");
    rejected = true;
    d.DestroyShaderModule(dv->device, fresh, nullptr);
    fresh = VK_NULL_HANDLE;
  }
  if (!fresh) rebuild_all(dv->fs);

  if (dv->custom_fs) d.DestroyShaderModule(dv->device, dv->custom_fs, nullptr);
  dv->custom_fs = fresh;
  dv->shader_status = fresh ? framefx::kShaderCustom : rejected ? framefx::kShaderRejected : framefx::kShaderBuiltin;
  dv->last_stats_ns = 0;  // publish the new status right away
  log_msg("shader generation %u: %s (%zu words)", dv->spv_gen,
          fresh ? "custom chain" : rejected ? "rejected, built-in" : "built-in", w.size());
}

static void publish_stats(DeviceData* dv, const Swapchain& sc, uint32_t status) {
  const uint64_t now = framefx::monotonic_ns();
  if (now - dv->last_stats_ns < 250000000ull) return;
  dv->last_stats_ns = now;
  framefx::Stats st;
  st.update_ns = now;
  st.gpu_ms = dv->gpu_ms;
  st.width = sc.extent.width;
  st.height = sc.extent.height;
  st.format = uint32_t(sc.format);
  st.status = status;
  st.frames = dv->frames;
  st.shader_status = dv->shader_status;
  st.shader_generation = dv->spv_gen;
  framefx::seq_write(g_shm->stats, st);
}

// ------------------------------------------------------------- intercepts --

static VKAPI_ATTR VkResult VKAPI_CALL CreateInstance(const VkInstanceCreateInfo* ci, const VkAllocationCallbacks* alloc,
                                                     VkInstance* out) {
  auto* chain = const_cast<VkLayerInstanceCreateInfo*>(static_cast<const VkLayerInstanceCreateInfo*>(ci->pNext));
  while (chain && !(chain->sType == VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO && chain->function == VK_LAYER_LINK_INFO))
    chain = const_cast<VkLayerInstanceCreateInfo*>(static_cast<const VkLayerInstanceCreateInfo*>(chain->pNext));
  if (!chain) return VK_ERROR_INITIALIZATION_FAILED;

  PFN_vkGetInstanceProcAddr gipa = chain->u.pLayerInfo->pfnNextGetInstanceProcAddr;
  chain->u.pLayerInfo = chain->u.pLayerInfo->pNext;
  auto create = reinterpret_cast<PFN_vkCreateInstance>(gipa(VK_NULL_HANDLE, "vkCreateInstance"));
  VkResult r = create(ci, alloc, out);
  if (r != VK_SUCCESS) return r;

  auto data = std::make_unique<InstanceData>();
  data->instance = *out;
  load(data->d, *out, gipa);
  std::lock_guard<std::mutex> l(g_mtx);
  g_instances[key(*out)] = std::move(data);
  return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL DestroyInstance(VkInstance inst, const VkAllocationCallbacks* alloc) {
  InstanceData* data = get_instance(key(inst));
  if (!data) return;
  PFN_vkDestroyInstance destroy = data->d.DestroyInstance;
  {
    std::lock_guard<std::mutex> l(g_mtx);
    g_instances.erase(key(inst));
  }
  destroy(inst, alloc);
}

static VKAPI_ATTR VkResult VKAPI_CALL CreateDevice(VkPhysicalDevice phys, const VkDeviceCreateInfo* ci,
                                                   const VkAllocationCallbacks* alloc, VkDevice* out) {
  InstanceData* inst = get_instance(key(phys));
  if (!inst) return VK_ERROR_INITIALIZATION_FAILED;

  PFN_vkSetDeviceLoaderData set_loader_data = nullptr;
  VkLayerDeviceCreateInfo* link = nullptr;
  for (auto* p = const_cast<VkLayerDeviceCreateInfo*>(static_cast<const VkLayerDeviceCreateInfo*>(ci->pNext)); p;
       p = const_cast<VkLayerDeviceCreateInfo*>(static_cast<const VkLayerDeviceCreateInfo*>(p->pNext))) {
    if (p->sType != VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO) continue;
    if (p->function == VK_LAYER_LINK_INFO && !link) link = p;
    if (p->function == VK_LOADER_DATA_CALLBACK) set_loader_data = p->u.pfnSetDeviceLoaderData;
  }
  if (!link) return VK_ERROR_INITIALIZATION_FAILED;

  PFN_vkGetInstanceProcAddr gipa = link->u.pLayerInfo->pfnNextGetInstanceProcAddr;
  PFN_vkGetDeviceProcAddr gdpa = link->u.pLayerInfo->pfnNextGetDeviceProcAddr;
  link->u.pLayerInfo = link->u.pLayerInfo->pNext;
  auto create = reinterpret_cast<PFN_vkCreateDevice>(gipa(inst->instance, "vkCreateDevice"));
  VkResult r = create(phys, ci, alloc, out);
  if (r != VK_SUCCESS) return r;

  auto dv = std::make_unique<DeviceData>();
  dv->device = *out;
  dv->phys = phys;
  dv->inst = inst;
  dv->set_loader_data = set_loader_data;
  load(dv->d, *out, gdpa);
  inst->d.GetPhysicalDeviceProperties(phys, &dv->props);
  inst->d.GetPhysicalDeviceMemoryProperties(phys, &dv->mem);
  uint32_t nfam = 0;
  inst->d.GetPhysicalDeviceQueueFamilyProperties(phys, &nfam, nullptr);
  dv->families.resize(nfam);
  inst->d.GetPhysicalDeviceQueueFamilyProperties(phys, &nfam, dv->families.data());

  dv->active = decide_process_active() && dv->d.CreateSwapchainKHR && dv->d.QueuePresentKHR && set_loader_data;
  if (dv->active) log_msg("device '%s' ready for post-processing", dv->props.deviceName);

  std::lock_guard<std::mutex> l(g_mtx);
  g_devices[key(*out)] = std::move(dv);
  return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL DestroyDevice(VkDevice device, const VkAllocationCallbacks* alloc) {
  DeviceData* dv = get_device(key(device));
  if (!dv) return;
  PFN_vkDestroyDevice destroy = dv->d.DestroyDevice;
  {
    std::lock_guard<std::mutex> l(dv->mtx);
    if (dv->active) {
      dv->d.DeviceWaitIdle(device);
      for (auto& kv : dv->swapchains) destroy_swapchain_data(dv, *kv.second);
      dv->swapchains.clear();
      destroy_shared(dv);
    }
  }
  {
    std::lock_guard<std::mutex> l(g_mtx);
    g_devices.erase(key(device));
  }
  destroy(device, alloc);
}

static VKAPI_ATTR void VKAPI_CALL GetDeviceQueue(VkDevice device, uint32_t family, uint32_t index, VkQueue* q) {
  DeviceData* dv = get_device(key(device));
  dv->d.GetDeviceQueue(device, family, index, q);
  if (*q) {
    std::lock_guard<std::mutex> l(dv->mtx);
    dv->queue_family[*q] = family;
  }
}

static VKAPI_ATTR void VKAPI_CALL GetDeviceQueue2(VkDevice device, const VkDeviceQueueInfo2* info, VkQueue* q) {
  DeviceData* dv = get_device(key(device));
  dv->d.GetDeviceQueue2(device, info, q);
  if (*q) {
    std::lock_guard<std::mutex> l(dv->mtx);
    dv->queue_family[*q] = info->queueFamilyIndex;
  }
}

static VKAPI_ATTR VkResult VKAPI_CALL CreateSwapchainKHR(VkDevice device, const VkSwapchainCreateInfoKHR* ci,
                                                         const VkAllocationCallbacks* alloc, VkSwapchainKHR* out) {
  DeviceData* dv = get_device(key(device));
  if (!dv->active || ci->imageArrayLayers != 1 || (ci->flags & VK_SWAPCHAIN_CREATE_PROTECTED_BIT_KHR) ||
      access(framefx::kill_switch_file().c_str(), F_OK) == 0)
    return dv->d.CreateSwapchainKHR(device, ci, alloc, out);

  VkSwapchainCreateInfoKHR mod = *ci;
  mod.imageUsage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
  VkResult r = dv->d.CreateSwapchainKHR(device, &mod, alloc, out);
  if (r != VK_SUCCESS) return r;

  uint32_t n = 0;
  dv->d.GetSwapchainImagesKHR(device, *out, &n, nullptr);
  std::vector<VkImage> real(n);
  dv->d.GetSwapchainImagesKHR(device, *out, &n, real.data());

  auto sc = std::make_unique<Swapchain>();
  sc->handle = *out;
  sc->format = ci->imageFormat;
  sc->extent = ci->imageExtent;

  std::lock_guard<std::mutex> l(dv->mtx);
  if (!build_swapchain(dv, *sc, *ci, real)) {
    destroy_swapchain_data(dv, *sc);
    log_msg("swapchain setup failed; presenting unprocessed");
    write_status(framefx::kLayerError);
    return VK_SUCCESS;  // unmanaged: the app gets the real images
  }
  dv->swapchains[*out] = std::move(sc);
  return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL DestroySwapchainKHR(VkDevice device, VkSwapchainKHR swapchain,
                                                      const VkAllocationCallbacks* alloc) {
  DeviceData* dv = get_device(key(device));
  {
    std::lock_guard<std::mutex> l(dv->mtx);
    auto it = dv->swapchains.find(swapchain);
    if (it != dv->swapchains.end()) {
      wait_our_work(dv);
      destroy_swapchain_data(dv, *it->second);
      dv->swapchains.erase(it);
    }
  }
  dv->d.DestroySwapchainKHR(device, swapchain, alloc);
}

static VKAPI_ATTR VkResult VKAPI_CALL GetSwapchainImagesKHR(VkDevice device, VkSwapchainKHR swapchain, uint32_t* count,
                                                            VkImage* images) {
  DeviceData* dv = get_device(key(device));
  std::lock_guard<std::mutex> l(dv->mtx);
  auto it = dv->swapchains.find(swapchain);
  if (it == dv->swapchains.end()) return dv->d.GetSwapchainImagesKHR(device, swapchain, count, images);
  const auto& slots = it->second->slots;
  if (!images) {
    *count = uint32_t(slots.size());
    return VK_SUCCESS;
  }
  const uint32_t n = std::min<uint32_t>(*count, uint32_t(slots.size()));
  for (uint32_t i = 0; i < n; ++i) images[i] = slots[i].shadow;
  *count = n;
  return n < slots.size() ? VK_INCOMPLETE : VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL QueuePresentKHR(VkQueue queue, const VkPresentInfoKHR* pi) {
  DeviceData* dv = get_device(key(queue));
  if (!dv->active) return dv->d.QueuePresentKHR(queue, pi);

  std::unique_lock<std::mutex> l(dv->mtx);
  std::vector<std::pair<Swapchain*, uint32_t>> work;
  for (uint32_t i = 0; i < pi->swapchainCount; ++i) {
    auto it = dv->swapchains.find(pi->pSwapchains[i]);
    if (it != dv->swapchains.end()) work.emplace_back(it->second.get(), pi->pImageIndices[i]);
  }
  if (work.empty()) {
    l.unlock();
    return dv->d.QueuePresentKHR(queue, pi);
  }

  auto fam_it = dv->queue_family.find(queue);
  const uint32_t family = fam_it == dv->queue_family.end() ? 0 : fam_it->second;
  if (family >= dv->families.size() || !(dv->families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT)) {
    if (!dv->warned_queue) {
      log_msg("present queue family %u has no graphics support; cannot post-process", family);
      dv->warned_queue = true;
      write_status(framefx::kLayerError);
    }
    l.unlock();
    return dv->d.QueuePresentKHR(queue, pi);  // frames will be stale: crash guard handles next start
  }
  if (!ensure_pool(dv, family)) {
    l.unlock();
    return dv->d.QueuePresentKHR(queue, pi);
  }

  framefx::Params p;
  if (framefx::seq_read(g_shm->params, p)) dv->params = p;
  if (framefx::spv_read_if_new(g_shm, dv->spv_gen, dv->spv_buf)) apply_custom_shader(dv);

  const uint32_t ring_idx = next_ring_entry(dv);
  RingEntry& ring = dv->ring[ring_idx];
  const bool timed = dv->queries && dv->families[family].timestampValidBits > 0;

  std::vector<VkCommandBuffer> cmds;
  std::vector<VkSemaphore> signals;
  for (size_t i = 0; i < work.size(); ++i) {
    Swapchain& sc = *work[i].first;
    Slot& s = sc.slots[work[i].second];
    if (s.ring_idx >= 0) {
      RingEntry& prev = dv->ring[s.ring_idx];
      if (prev.submitted && prev.gen == s.ring_gen)
        dv->d.WaitForFences(dv->device, 1, &prev.fence, VK_TRUE, UINT64_MAX);
    }
    if (!ensure_cmd(dv, s)) {
      l.unlock();
      return dv->d.QueuePresentKHR(queue, pi);
    }
    if (framefx::lut_read_if_new(g_shm, s.lut_gen, static_cast<uint16_t*>(s.staging_ptr))) s.lut_upload = true;
    if (!record(dv, sc, s, i == 0, i + 1 == work.size(), ring_idx, timed)) {
      l.unlock();
      return dv->d.QueuePresentKHR(queue, pi);
    }
    s.ring_idx = int(ring_idx);
    s.ring_gen = ring.gen;
    cmds.push_back(s.cmd);
    signals.push_back(s.done);
  }

  std::vector<VkPipelineStageFlags> stages(pi->waitSemaphoreCount, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
  VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  si.waitSemaphoreCount = pi->waitSemaphoreCount;
  si.pWaitSemaphores = pi->pWaitSemaphores;
  si.pWaitDstStageMask = stages.data();
  si.commandBufferCount = uint32_t(cmds.size());
  si.pCommandBuffers = cmds.data();
  si.signalSemaphoreCount = uint32_t(signals.size());
  si.pSignalSemaphores = signals.data();
  VkResult r = dv->d.QueueSubmit(queue, 1, &si, ring.fence);
  if (r != VK_SUCCESS) {
    log_msg("vkQueueSubmit failed: %d", r);
    write_status(framefx::kLayerError);
    return r;
  }
  ring.submitted = true;
  ring.timed = timed;

  VkPresentInfoKHR out = *pi;
  out.waitSemaphoreCount = uint32_t(signals.size());
  out.pWaitSemaphores = signals.data();

  dv->frames += 1;
  if (dv->frames == kGuardResetFrames) write_guard(0);
  publish_stats(dv, *work[0].first, framefx::kLayerActive);

  l.unlock();
  return dv->d.QueuePresentKHR(queue, &out);
}

// -------------------------------------------------------------- lookup --

static PFN_vkVoidFunction device_hook(const char* name) {
#define FX_HOOK(fn) \
  if (std::strcmp(name, "vk" #fn) == 0) return reinterpret_cast<PFN_vkVoidFunction>(&fn);
  FX_HOOK(DestroyDevice)
  FX_HOOK(GetDeviceQueue)
  FX_HOOK(GetDeviceQueue2)
  FX_HOOK(CreateSwapchainKHR)
  FX_HOOK(DestroySwapchainKHR)
  FX_HOOK(GetSwapchainImagesKHR)
  FX_HOOK(QueuePresentKHR)
#undef FX_HOOK
  return nullptr;
}

static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL GetDeviceProcAddr(VkDevice device, const char* name);

static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL GetInstanceProcAddr(VkInstance instance, const char* name) {
  if (std::strcmp(name, "vkGetInstanceProcAddr") == 0)
    return reinterpret_cast<PFN_vkVoidFunction>(&GetInstanceProcAddr);
  if (std::strcmp(name, "vkCreateInstance") == 0) return reinterpret_cast<PFN_vkVoidFunction>(&CreateInstance);
  if (std::strcmp(name, "vkDestroyInstance") == 0) return reinterpret_cast<PFN_vkVoidFunction>(&DestroyInstance);
  if (std::strcmp(name, "vkCreateDevice") == 0) return reinterpret_cast<PFN_vkVoidFunction>(&CreateDevice);
  if (std::strcmp(name, "vkGetDeviceProcAddr") == 0)
    return reinterpret_cast<PFN_vkVoidFunction>(&GetDeviceProcAddr);
  if (PFN_vkVoidFunction f = device_hook(name)) {
    // Only claim GetDeviceQueue2 if the next layer has it.
    if (!instance) return f;
    InstanceData* data = get_instance(key(instance));
    if (data && data->d.GetInstanceProcAddr(instance, name)) return f;
    return nullptr;
  }
  if (!instance) return nullptr;
  InstanceData* data = get_instance(key(instance));
  return data ? data->d.GetInstanceProcAddr(instance, name) : nullptr;
}

static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL GetDeviceProcAddr(VkDevice device, const char* name) {
  DeviceData* dv = get_device(key(device));
  if (!dv) return nullptr;
  if (std::strcmp(name, "vkGetDeviceProcAddr") == 0)
    return reinterpret_cast<PFN_vkVoidFunction>(&GetDeviceProcAddr);
  PFN_vkVoidFunction next = dv->d.GetDeviceProcAddr(device, name);
  if (!next) return nullptr;  // not enabled on this device: never claim it
  const bool lifecycle = std::strcmp(name, "vkDestroyDevice") == 0 || std::strcmp(name, "vkGetDeviceQueue") == 0 ||
                         std::strcmp(name, "vkGetDeviceQueue2") == 0;
  if (lifecycle || dv->active)
    if (PFN_vkVoidFunction f = device_hook(name)) return f;
  return next;
}

}  // namespace fx

FX_EXPORT VKAPI_ATTR VkResult VKAPI_CALL vkNegotiateLoaderLayerInterfaceVersion(VkNegotiateLayerInterface* v) {
  if (!v || v->sType != LAYER_NEGOTIATE_INTERFACE_STRUCT) return VK_ERROR_INITIALIZATION_FAILED;
  if (v->loaderLayerInterfaceVersion >= 2) {
    v->pfnGetInstanceProcAddr = &fx::GetInstanceProcAddr;
    v->pfnGetDeviceProcAddr = &fx::GetDeviceProcAddr;
    v->pfnGetPhysicalDeviceProcAddr = nullptr;
    v->loaderLayerInterfaceVersion = 2;
  }
  return VK_SUCCESS;
}
