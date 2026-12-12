// FrameFX layer bench: runs VkLayer_framefx on the real GPU, the way vrcompositor
// drives it, with a headless surface instead of the headset display.
//
//   framefx_bench run --out DIR [--track barrier|renderpass|fallback] [--presets DIR]
//                     [--dump] [--perf FRAMES] [--cases a,b,...]
//   framefx_bench compare DIR_A DIR_B        per-image difference of two runs
//
// `run` writes, per test case, the image the layer presented (DIR/<case>.raw,
// BGRA bytes) with --dump, and the GPU time and cycles this process used per
// frame (DIR/perf.csv, from /proc/self/fdinfo) with --perf. Run it through
// tests/bench/run.sh, which points the Vulkan loader at the freshly built layer
// and keeps everything away from the installed FrameFX and its settings.
//
// A frame: acquire, "compositor" command buffer (upload the test picture, end in
// PRESENT_SRC through a barrier or a render pass), submit, present, wait idle.

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include <dirent.h>
#include <dlfcn.h>

#include "apply.h"
#include "framefx_shm.h"
#include "preset.h"

namespace {

constexpr uint32_t kW = 4320, kH = 2160;  // the Steam Frame compositor's swapchain
constexpr VkFormat kFormat = VK_FORMAT_B8G8R8A8_SRGB;

#define VKF(name) PFN_vk##name name = nullptr;
struct Vk {
  VKF(GetInstanceProcAddr) VKF(CreateInstance) VKF(DestroyInstance) VKF(EnumeratePhysicalDevices)
  VKF(GetPhysicalDeviceQueueFamilyProperties) VKF(GetPhysicalDeviceMemoryProperties)
  VKF(GetPhysicalDeviceProperties) VKF(CreateDevice) VKF(GetDeviceProcAddr) VKF(CreateHeadlessSurfaceEXT)
  VKF(GetPhysicalDeviceSurfaceCapabilitiesKHR) VKF(DestroySurfaceKHR)
  VKF(GetDeviceQueue) VKF(CreateSwapchainKHR) VKF(DestroySwapchainKHR) VKF(GetSwapchainImagesKHR)
  VKF(AcquireNextImageKHR) VKF(QueuePresentKHR) VKF(QueueSubmit) VKF(QueueWaitIdle) VKF(DeviceWaitIdle)
  VKF(DestroyDevice) VKF(CreateBuffer) VKF(GetBufferMemoryRequirements) VKF(AllocateMemory)
  VKF(BindBufferMemory) VKF(MapMemory) VKF(CreateCommandPool) VKF(AllocateCommandBuffers)
  VKF(BeginCommandBuffer) VKF(EndCommandBuffer) VKF(ResetCommandBuffer) VKF(CmdPipelineBarrier)
  VKF(CmdCopyBufferToImage) VKF(CreateRenderPass) VKF(CreateImageView) VKF(CreateFramebuffer)
  VKF(CmdBeginRenderPass) VKF(CmdEndRenderPass) VKF(CreateSemaphore)
};
#undef VKF

Vk vk;

void die(const char* what, VkResult r = VK_SUCCESS) {
  std::fprintf(stderr, "bench: %s failed (%d)\n", what, int(r));
  std::exit(1);
}
#define CK(expr)                        \
  do {                                  \
    VkResult r_ = (expr);               \
    if (r_ != VK_SUCCESS) die(#expr, r_); \
  } while (0)

// ------------------------------------------------------------ picture --

uint32_t ihash(uint32_t x, uint32_t y, uint32_t s) {
  uint32_t v = x * 0x8da6b343u ^ y * 0xd8163841u ^ s * 0xcb1ab31fu;
  v ^= v >> 15;
  v *= 0x2c1b3c6du;
  v ^= v >> 12;
  v *= 0x297a2d39u;
  v ^= v >> 15;
  return v;
}

uint8_t clamp8(int v) { return uint8_t(std::min(255, std::max(0, v))); }

// One sRGB-encoded RGB value per pixel: 16 kinds of content per eye, picked to
// exercise every stage (banding for deband, edges and text for sharpening,
// colour ramps for the LUT, near-black and near-white for levels).
void pixel(uint32_t x, uint32_t y, uint8_t rgb[3]) {
  const uint32_t eye = x / (kW / 2);
  const uint32_t lx = (x % (kW / 2)) + eye * 7;  // the eyes differ a little
  const uint32_t cell = (y / 540) * 4 + std::min<uint32_t>(lx / 540, 3);
  const float u = float(lx % 540) / 539.0f, v = float(y % 540) / 539.0f;
  int r = 0, g = 0, b = 0;
  switch (cell) {
    case 0: r = g = b = int(u * 255.0f + 0.5f); break;
    case 1: r = g = b = 40 + int(u * 16.0f); break;                      // shallow ramp: banding
    case 2: r = 70 + int(v * 12.0f), g = 120 + int(v * 14.0f), b = 200 + int(v * 10.0f); break;  // sky
    case 3: { uint32_t h = ihash(x, y, 1); r = h & 255, g = (h >> 8) & 255, b = (h >> 16) & 255; } break;
    case 4: r = g = b = ((lx + y) & 1) ? 255 : 0; break;                 // 1 px checker
    case 5: r = g = b = (lx % 3 == 0) ? 230 : 30; break;                 // fine stripes
    case 6: {                                                            // "text"
      const uint32_t cx = lx / 6, cy = y / 9;
      const bool glyph = (ihash(cx, cy, 2) & 3) != 0 && (lx % 6) < 4 && (y % 9) < 7 &&
                         (ihash(lx, y, 3) & 7) < 5;
      r = g = b = glyph ? 20 : 235;
    } break;
    case 7: {                                                            // hue sweep
      const float h = u * 6.0f, f = h - std::floor(h);
      const int i = int(h) % 6, q = int((1 - f) * 255), t = int(f * 255);
      const int tab[6][3] = {{255, t, 0}, {q, 255, 0}, {0, 255, t}, {0, q, 255}, {t, 0, 255}, {255, 0, q}};
      const float s = 0.4f + 0.6f * v;
      r = int(tab[i][0] * s), g = int(tab[i][1] * s), b = int(tab[i][2] * s);
    } break;
    case 8: r = g = b = int(u * 24.0f); break;                           // near black
    case 9: r = g = b = 230 + int(u * 25.0f); break;                     // near white
    case 10: {
      const float d = std::sqrt((u - 0.5f) * (u - 0.5f) + (v - 0.5f) * (v - 0.5f));
      r = int(255 * (1 - d)), g = int(180 * (1 - d)), b = int(90 + 60 * d);
    } break;
    case 11: { const int n = int(ihash(x, y, 4) % 7) - 3; r = g = b = 128 + n; } break;  // soft noise
    case 12: { uint32_t h = ihash(lx / 60, y / 60, 5); r = h & 255, g = (h >> 8) & 255, b = (h >> 16) & 255; } break;
    case 13: r = 190 + int(u * 40), g = 140 + int(u * 35), b = 110 + int(v * 30); break;    // skin
    case 14: r = g = b = ((lx + 2 * y) % 11 < 2) ? 250 : 60; break;      // diagonal lines
    default: { const int n = int(ihash(x, y, 6) % 31) - 15; r = int(u * 200) + n, g = int(v * 200) + n, b = 100 + n; }
  }
  rgb[0] = clamp8(r), rgb[1] = clamp8(g), rgb[2] = clamp8(b);
}

void fill_picture(uint8_t* bgra) {
  for (uint32_t y = 0; y < kH; ++y)
    for (uint32_t x = 0; x < kW; ++x) {
      uint8_t c[3];
      pixel(x, y, c);
      uint8_t* p = bgra + (size_t(y) * kW + x) * 4;
      p[0] = c[2], p[1] = c[1], p[2] = c[0], p[3] = 255;
    }
}

// -------------------------------------------------------------- cases --

struct Case {
  std::string name;
  framefx::RuntimeState state;
};

std::vector<Case> make_cases(const std::string& presets_dir) {
  std::vector<Case> out;
  std::vector<std::string> files;
  if (DIR* d = opendir(presets_dir.c_str())) {
    while (dirent* e = readdir(d)) {
      std::string n = e->d_name;
      if (n.size() > 5 && n.substr(n.size() - 5) == ".json" && n != "schema.json") files.push_back(n);
    }
    closedir(d);
  }
  std::sort(files.begin(), files.end());
  std::map<std::string, framefx::Preset> by_name;
  for (const std::string& f : files) {
    std::string text, err;
    framefx::Preset p;
    if (!framefx::read_text_file(presets_dir + "/" + f, text) || !framefx::preset_from_json(text, p, &err)) {
      std::fprintf(stderr, "bench: cannot read preset %s: %s\n", f.c_str(), err.c_str());
      std::exit(1);
    }
    const std::string id = f.substr(0, f.size() - 5);
    by_name[id] = p;
    Case c{id, {}};
    c.state.enabled = true;
    c.state.preset = p;
    out.push_back(c);
  }
  auto add = [&](const std::string& name, const framefx::Preset& p, bool enabled, bool ab) {
    Case c{name, {}};
    c.state.enabled = enabled;
    c.state.bypass_right = ab;
    c.state.preset = p;
    out.push_back(c);
  };
  framefx::Preset neutral;
  add("x-off", by_name.count("crisp") ? by_name["crisp"] : neutral, false, false);
  add("x-ab-crisp", by_name.count("crisp") ? by_name["crisp"] : neutral, true, true);
  framefx::Preset sh = neutral;
  sh.sharpen.strength = 1.0f, sh.sharpen.anti_halo = 0.3f, sh.sharpen.center_weight = 0.5f;
  add("x-sharpen-only", sh, true, false);
  framefx::Preset centre = sh;
  centre.sharpen.center_weight = 1.0f;  // corners get no sharpening at all
  add("x-sharpen-centre", centre, true, false);
  framefx::Preset col = by_name.count("night-light") ? by_name["night-light"] : neutral;
  col.sharpen.strength = 0, col.deband.strength = 0, col.deband.dither = 0;
  add("x-colour-only", col, true, false);
  framefx::Preset dith = neutral;
  dith.deband.dither = 0.5f;
  add("x-dither-only", dith, true, false);
  framefx::Preset db = neutral;
  db.deband.strength = 1.0f;
  add("x-deband-only", db, true, false);
  framefx::Preset ex = neutral;
  ex.sharpen.strength = 3.0f, ex.deband.strength = 2.0f, ex.deband.dither = 2.0f;
  ex.color.contrast = 0.5f, ex.color.saturation = 0.5f, ex.levels.black = 0.05f, ex.levels.gamma = 1.3f;
  add("x-extreme", ex, true, false);
  // Lighter lens edges (off by default, changes the picture there).
  for (const char* id : {"crisp", "dark-scenes", "night-light", "ultra-sharp"}) {
    if (!by_name.count(id)) continue;
    add(std::string("x-lite-") + id, by_name[id], true, false);
    out.back().state.lite_edges = true;
  }
  return out;
}

// ------------------------------------------------------------ fdinfo --

struct GpuUse {
  double engine_ns = 0, cycles = 0;
};

GpuUse gpu_use() {
  GpuUse u;
  DIR* d = opendir("/proc/self/fdinfo");
  if (!d) return u;
  while (dirent* e = readdir(d)) {
    if (e->d_name[0] == '.') continue;
    std::ifstream f(std::string("/proc/self/fdinfo/") + e->d_name);
    std::string line;
    bool msm = false;
    double ns = 0, cyc = 0;
    while (std::getline(f, line)) {
      if (line.rfind("drm-driver:", 0) == 0 && line.find("msm") != std::string::npos) msm = true;
      if (line.rfind("drm-engine-gpu:", 0) == 0) ns = std::strtod(line.c_str() + 15, nullptr);
      if (line.rfind("drm-cycles-gpu:", 0) == 0) cyc = std::strtod(line.c_str() + 15, nullptr);
    }
    if (msm) u.engine_ns += ns, u.cycles += cyc;
  }
  closedir(d);
  return u;
}

// ------------------------------------------------------------- vulkan --

struct Ctx {
  VkInstance inst = VK_NULL_HANDLE;
  VkPhysicalDevice phys = VK_NULL_HANDLE;
  VkDevice dev = VK_NULL_HANDLE;
  VkQueue queue = VK_NULL_HANDLE;
  uint32_t family = 0;
  VkSurfaceKHR surface = VK_NULL_HANDLE;
  VkSwapchainKHR swapchain = VK_NULL_HANDLE;
  std::vector<VkImage> images;
  std::vector<VkFramebuffer> fbs;
  VkRenderPass rp = VK_NULL_HANDLE;
  VkBuffer picture = VK_NULL_HANDLE;
  VkCommandPool pool = VK_NULL_HANDLE;
  VkCommandBuffer cmd[2] = {};
  VkSemaphore acquired = VK_NULL_HANDLE, rendered = VK_NULL_HANDLE, mid = VK_NULL_HANDLE;
};

uint32_t find_memory(const Ctx& c, uint32_t bits, VkMemoryPropertyFlags want) {
  VkPhysicalDeviceMemoryProperties mp;
  vk.GetPhysicalDeviceMemoryProperties(c.phys, &mp);
  for (uint32_t i = 0; i < mp.memoryTypeCount; ++i)
    if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want) return i;
  die("find_memory");
  return 0;
}

void setup(Ctx& c) {
  void* lib = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
  if (!lib) die("dlopen libvulkan.so.1");
  vk.GetInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(lib, "vkGetInstanceProcAddr"));
  vk.CreateInstance = reinterpret_cast<PFN_vkCreateInstance>(vk.GetInstanceProcAddr(nullptr, "vkCreateInstance"));

  const char* iext[] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_EXT_HEADLESS_SURFACE_EXTENSION_NAME};
  VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
  app.pApplicationName = "framefx_bench";
  app.apiVersion = VK_API_VERSION_1_1;
  VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
  ici.pApplicationInfo = &app;
  ici.enabledExtensionCount = 2;
  ici.ppEnabledExtensionNames = iext;
  CK(vk.CreateInstance(&ici, nullptr, &c.inst));
#define LI(name) vk.name = reinterpret_cast<PFN_vk##name>(vk.GetInstanceProcAddr(c.inst, "vk" #name));
  LI(DestroyInstance) LI(EnumeratePhysicalDevices) LI(GetPhysicalDeviceQueueFamilyProperties)
  LI(GetPhysicalDeviceMemoryProperties) LI(GetPhysicalDeviceProperties) LI(CreateDevice) LI(GetDeviceProcAddr)
  LI(CreateHeadlessSurfaceEXT) LI(GetPhysicalDeviceSurfaceCapabilitiesKHR) LI(DestroySurfaceKHR)
#undef LI
  uint32_t n = 1;
  vk.EnumeratePhysicalDevices(c.inst, &n, &c.phys);
  if (!n) die("no GPU");
  uint32_t nf = 0;
  vk.GetPhysicalDeviceQueueFamilyProperties(c.phys, &nf, nullptr);
  std::vector<VkQueueFamilyProperties> fams(nf);
  vk.GetPhysicalDeviceQueueFamilyProperties(c.phys, &nf, fams.data());
  while (c.family < nf && !(fams[c.family].queueFlags & VK_QUEUE_GRAPHICS_BIT)) ++c.family;

  const float prio = 1.0f;
  VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
  qci.queueFamilyIndex = c.family;
  qci.queueCount = 1;
  qci.pQueuePriorities = &prio;
  const char* dext[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
  VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
  dci.queueCreateInfoCount = 1;
  dci.pQueueCreateInfos = &qci;
  dci.enabledExtensionCount = 1;
  dci.ppEnabledExtensionNames = dext;
  CK(vk.CreateDevice(c.phys, &dci, nullptr, &c.dev));
#define LD(name) vk.name = reinterpret_cast<PFN_vk##name>(vk.GetDeviceProcAddr(c.dev, "vk" #name));
  LD(GetDeviceQueue) LD(CreateSwapchainKHR) LD(DestroySwapchainKHR) LD(GetSwapchainImagesKHR) LD(AcquireNextImageKHR)
  LD(QueuePresentKHR) LD(QueueSubmit) LD(QueueWaitIdle) LD(DeviceWaitIdle) LD(DestroyDevice) LD(CreateBuffer)
  LD(GetBufferMemoryRequirements) LD(AllocateMemory) LD(BindBufferMemory) LD(MapMemory) LD(CreateCommandPool)
  LD(AllocateCommandBuffers) LD(BeginCommandBuffer) LD(EndCommandBuffer) LD(ResetCommandBuffer)
  LD(CmdPipelineBarrier) LD(CmdCopyBufferToImage) LD(CreateRenderPass) LD(CreateImageView) LD(CreateFramebuffer)
  LD(CmdBeginRenderPass) LD(CmdEndRenderPass) LD(CreateSemaphore)
#undef LD
  vk.GetDeviceQueue(c.dev, c.family, 0, &c.queue);

  VkHeadlessSurfaceCreateInfoEXT hci{VK_STRUCTURE_TYPE_HEADLESS_SURFACE_CREATE_INFO_EXT};
  CK(vk.CreateHeadlessSurfaceEXT(c.inst, &hci, nullptr, &c.surface));
  VkSurfaceCapabilitiesKHR caps{};
  vk.GetPhysicalDeviceSurfaceCapabilitiesKHR(c.phys, c.surface, &caps);
  VkSwapchainCreateInfoKHR sci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
  sci.surface = c.surface;
  sci.minImageCount = std::max(2u, caps.minImageCount);
  sci.imageFormat = kFormat;
  sci.imageColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
  sci.imageExtent = {kW, kH};
  sci.imageArrayLayers = 1;
  sci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  sci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
  sci.preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
  sci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
  sci.presentMode = VK_PRESENT_MODE_FIFO_KHR;
  sci.clipped = VK_TRUE;
  CK(vk.CreateSwapchainKHR(c.dev, &sci, nullptr, &c.swapchain));
  uint32_t ni = 0;
  vk.GetSwapchainImagesKHR(c.dev, c.swapchain, &ni, nullptr);
  c.images.resize(ni);
  vk.GetSwapchainImagesKHR(c.dev, c.swapchain, &ni, c.images.data());

  // Render pass that only moves the image to PRESENT_SRC (the compositor's last pass).
  VkAttachmentDescription att{};
  att.format = kFormat;
  att.samples = VK_SAMPLE_COUNT_1_BIT;
  att.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
  att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
  att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
  att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
  att.initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  att.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
  VkAttachmentReference ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
  VkSubpassDescription sub{};
  sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
  sub.colorAttachmentCount = 1;
  sub.pColorAttachments = &ref;
  VkRenderPassCreateInfo rpi{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
  rpi.attachmentCount = 1;
  rpi.pAttachments = &att;
  rpi.subpassCount = 1;
  rpi.pSubpasses = &sub;
  CK(vk.CreateRenderPass(c.dev, &rpi, nullptr, &c.rp));
  for (VkImage img : c.images) {
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = img;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = kFormat;
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageView view;
    CK(vk.CreateImageView(c.dev, &vi, nullptr, &view));
    VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    fi.renderPass = c.rp;
    fi.attachmentCount = 1;
    fi.pAttachments = &view;
    fi.width = kW;
    fi.height = kH;
    fi.layers = 1;
    VkFramebuffer fb;
    CK(vk.CreateFramebuffer(c.dev, &fi, nullptr, &fb));
    c.fbs.push_back(fb);
  }

  // The test picture, uploaded every frame like a freshly composited frame.
  VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
  bi.size = VkDeviceSize(kW) * kH * 4;
  bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
  CK(vk.CreateBuffer(c.dev, &bi, nullptr, &c.picture));
  VkMemoryRequirements req;
  vk.GetBufferMemoryRequirements(c.dev, c.picture, &req);
  VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  ai.allocationSize = req.size;
  ai.memoryTypeIndex =
      find_memory(c, req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
  VkDeviceMemory mem;
  CK(vk.AllocateMemory(c.dev, &ai, nullptr, &mem));
  CK(vk.BindBufferMemory(c.dev, c.picture, mem, 0));
  void* ptr = nullptr;
  CK(vk.MapMemory(c.dev, mem, 0, VK_WHOLE_SIZE, 0, &ptr));
  fill_picture(static_cast<uint8_t*>(ptr));
  // FRAMEFX_BENCH_LENS=tests/bench/lens_spans.txt: black outside what the lenses
  // show (lo hi lo hi per row, from a real compositor frame), like a real frame.
  if (const char* lens = std::getenv("FRAMEFX_BENCH_LENS"); lens && *lens) {
    FILE* f = std::fopen(lens, "r");
    if (!f) die("FRAMEFX_BENCH_LENS");
    uint8_t* px = static_cast<uint8_t*>(ptr);
    const uint32_t view = kW / 2;
    for (uint32_t y = 0; y < kH; ++y) {
      int sp[4];
      if (std::fscanf(f, "%d %d %d %d", &sp[0], &sp[1], &sp[2], &sp[3]) != 4) die("lens spans");
      for (uint32_t x = 0; x < kW; ++x) {
        const int eye = int(x / view), lx = int(x % view);
        if (lx < sp[eye * 2] || lx > sp[eye * 2 + 1]) std::memset(px + (size_t(y) * kW + x) * 4, 0, 3);
      }
    }
    std::fclose(f);
  }

  VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
  pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
  pci.queueFamilyIndex = c.family;
  CK(vk.CreateCommandPool(c.dev, &pci, nullptr, &c.pool));
  VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
  cai.commandPool = c.pool;
  cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
  cai.commandBufferCount = 2;
  CK(vk.AllocateCommandBuffers(c.dev, &cai, c.cmd));
  VkSemaphoreCreateInfo smi{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
  CK(vk.CreateSemaphore(c.dev, &smi, nullptr, &c.acquired));
  CK(vk.CreateSemaphore(c.dev, &smi, nullptr, &c.rendered));
  CK(vk.CreateSemaphore(c.dev, &smi, nullptr, &c.mid));
}

void barrier(VkCommandBuffer cmd, VkImage img, VkImageLayout from, VkImageLayout to, VkAccessFlags src,
             VkAccessFlags dst, VkPipelineStageFlags ss, VkPipelineStageFlags ds) {
  VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
  b.srcAccessMask = src;
  b.dstAccessMask = dst;
  b.oldLayout = from;
  b.newLayout = to;
  b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  b.image = img;
  b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  vk.CmdPipelineBarrier(cmd, ss, ds, 0, 0, nullptr, 0, nullptr, 1, &b);
}

enum class Track { Barrier, RenderPass, Fallback };

// One compositor frame. `dump` (or empty): where the layer writes the result.
void frame(Ctx& c, Track track, const std::string& dump) {
  uint32_t idx = 0;
  CK(vk.AcquireNextImageKHR(c.dev, c.swapchain, UINT64_MAX, c.acquired, VK_NULL_HANDLE, &idx));
  VkImage img = c.images[idx];
  VkCommandBuffer cmd = c.cmd[0];
  CK(vk.ResetCommandBuffer(cmd, 0));
  VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  CK(vk.BeginCommandBuffer(cmd, &bi));
  barrier(cmd, img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
          VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
  VkBufferImageCopy region{};
  region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  region.imageExtent = {kW, kH, 1};
  vk.CmdCopyBufferToImage(cmd, c.picture, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
  if (track == Track::RenderPass) {
    barrier(cmd, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
    VkRenderPassBeginInfo rbi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    rbi.renderPass = c.rp;
    rbi.framebuffer = c.fbs[idx];
    rbi.renderArea = {{0, 0}, {kW, kH}};
    vk.CmdBeginRenderPass(cmd, &rbi, VK_SUBPASS_CONTENTS_INLINE);
    vk.CmdEndRenderPass(cmd);
  } else if (track == Track::Barrier) {
    barrier(cmd, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
            VK_ACCESS_TRANSFER_WRITE_BIT, 0, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
  } else {
    // Not finished in this submit: the layer cannot inject and processes at present.
    barrier(cmd, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_ACCESS_MEMORY_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
  }
  CK(vk.EndCommandBuffer(cmd));

  const VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
  VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  si.waitSemaphoreCount = 1;
  si.pWaitSemaphores = &c.acquired;
  si.pWaitDstStageMask = &wait_stage;
  si.commandBufferCount = 1;
  si.pCommandBuffers = &cmd;
  si.signalSemaphoreCount = 1;
  si.pSignalSemaphores = track == Track::Fallback ? &c.mid : &c.rendered;
  CK(vk.QueueSubmit(c.queue, 1, &si, VK_NULL_HANDLE));

  if (track == Track::Fallback) {
    VkCommandBuffer cmd2 = c.cmd[1];
    CK(vk.ResetCommandBuffer(cmd2, 0));
    CK(vk.BeginCommandBuffer(cmd2, &bi));
    barrier(cmd2, img, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_ACCESS_MEMORY_WRITE_BIT, 0,
            VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
    CK(vk.EndCommandBuffer(cmd2));
    const VkPipelineStageFlags all = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkSubmitInfo s2{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    s2.waitSemaphoreCount = 1;
    s2.pWaitSemaphores = &c.mid;
    s2.pWaitDstStageMask = &all;
    s2.commandBufferCount = 1;
    s2.pCommandBuffers = &cmd2;
    s2.signalSemaphoreCount = 1;
    s2.pSignalSemaphores = &c.rendered;
    CK(vk.QueueSubmit(c.queue, 1, &s2, VK_NULL_HANDLE));
  }

  VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
  pi.waitSemaphoreCount = 1;
  pi.pWaitSemaphores = &c.rendered;
  pi.swapchainCount = 1;
  pi.pSwapchains = &c.swapchain;
  pi.pImageIndices = &idx;
  if (!dump.empty()) setenv("FRAMEFX_TEST_DUMP", dump.c_str(), 1);
  const VkResult r = vk.QueuePresentKHR(c.queue, &pi);
  if (!dump.empty()) unsetenv("FRAMEFX_TEST_DUMP");
  if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) die("vkQueuePresentKHR", r);
  CK(vk.QueueWaitIdle(c.queue));
}

const char* pass_mode_name(uint32_t m) {
  return m == framefx::kPassInjected ? "injected" : m == framefx::kPassSeparate ? "separate" : "none";
}

int run(int argc, char** argv) {
  std::string out = ".", presets = "presets", track_s = "barrier", only;
  bool dump = false;
  int perf = 0;
  for (int i = 2; i < argc; ++i) {
    const std::string a = argv[i];
    auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : ""; };
    if (a == "--out") out = next();
    else if (a == "--presets") presets = next();
    else if (a == "--track") track_s = next();
    else if (a == "--dump") dump = true;
    else if (a == "--perf") perf = std::atoi(next().c_str());
    else if (a == "--cases") only = "," + next() + ",";
    else { std::fprintf(stderr, "bench: unknown argument %s\n", a.c_str()); return 2; }
  }
  const Track track = track_s == "renderpass" ? Track::RenderPass : track_s == "fallback" ? Track::Fallback : Track::Barrier;
  framefx::make_dirs(out);

  framefx::Shm* shm = framefx::shm_open_or_create(nullptr, nullptr);
  if (!shm) die("shared state");
  std::vector<Case> cases = make_cases(presets);
  if (!only.empty())
    cases.erase(std::remove_if(cases.begin(), cases.end(),
                               [&](const Case& c) { return only.find("," + c.name + ",") == std::string::npos; }),
                cases.end());
  // The layer decides how to set the swapchain up from the state at creation.
  {
    framefx::StateApplier a;
    a.apply(shm, cases.empty() ? framefx::RuntimeState{} : cases[0].state, true);
    shm->processing_wanted.store(std::getenv("BENCH_START_OFF") ? 0u : 1u);
  }

  Ctx c;
  setup(c);
  std::FILE* csv = nullptr;
  if (perf > 0) {
    csv = std::fopen((out + "/perf.csv").c_str(), "w");
    std::fprintf(csv, "case,track,frames,gpu_ms_per_frame,mcycles_per_frame,layer_gpu_ms,pass_mode\n");
  }
  framefx::StateApplier applier;
  for (const Case& cs : cases) {
    applier.apply(shm, cs.state, true);
    shm->processing_wanted.store(cs.state.enabled ? 1u : 0u, std::memory_order_release);
    for (int i = 0; i < 4; ++i) frame(c, track, "");  // every swapchain image picks the settings up
    framefx::Stats st{};
    if (dump) {
      frame(c, track, out + "/" + cs.name + ".raw");
      framefx::seq_read(shm->stats, st);
      std::printf("%-22s dumped   pass=%s status=%u\n", cs.name.c_str(), pass_mode_name(st.pass_mode), st.status);
    }
    if (perf > 0) {
      for (int i = 0; i < 20; ++i) frame(c, track, "");
      const GpuUse a = gpu_use();
      for (int i = 0; i < perf; ++i) frame(c, track, "");
      const GpuUse b = gpu_use();
      framefx::seq_read(shm->stats, st);
      const double ms = (b.engine_ns - a.engine_ns) / 1e6 / perf, mc = (b.cycles - a.cycles) / 1e6 / perf;
      std::fprintf(csv, "%s,%s,%d,%.4f,%.3f,%.4f,%s\n", cs.name.c_str(), track_s.c_str(), perf, ms, mc, st.gpu_ms,
                   pass_mode_name(st.pass_mode));
      std::fflush(csv);
      std::printf("%-22s %.3f ms GPU/frame  %.2f Mcycles/frame  (layer says %.3f ms, %s)\n", cs.name.c_str(), ms, mc,
                  st.gpu_ms, pass_mode_name(st.pass_mode));
    }
  }
  if (csv) std::fclose(csv);
  vk.DeviceWaitIdle(c.dev);
  std::fflush(stdout);
  std::_Exit(0);  // the driver and layer are torn down with the process
}

// ------------------------------------------------------------ compare --

bool read_file(const std::string& p, std::vector<uint8_t>& out) {
  std::ifstream f(p, std::ios::binary);
  if (!f) return false;
  out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
  return true;
}

int compare(int argc, char** argv) {
  if (argc < 4) return 2;
  const std::string da = argv[2], db = argv[3];
  std::vector<std::string> names;
  if (DIR* d = opendir(da.c_str())) {
    while (dirent* e = readdir(d)) {
      std::string n = e->d_name;
      if (n.size() > 4 && n.substr(n.size() - 4) == ".raw") names.push_back(n);
    }
    closedir(d);
  }
  std::sort(names.begin(), names.end());
  int worst_all = 0;
  std::printf("%-24s %8s %12s %10s\n", "case", "max diff", "pixels !=", "PSNR dB");
  for (const std::string& n : names) {
    std::vector<uint8_t> a, b;
    if (!read_file(da + "/" + n, a) || !read_file(db + "/" + n, b) || a.size() != b.size()) {
      std::printf("%-24s missing or different size\n", n.c_str());
      worst_all = 255;
      continue;
    }
    int worst = 0;
    size_t diff_px = 0;
    double se = 0;
    for (size_t i = 0; i < a.size(); i += 4) {
      int m = 0;
      for (int k = 0; k < 3; ++k) {
        const int d = std::abs(int(a[i + k]) - int(b[i + k]));
        m = std::max(m, d);
        se += double(d) * d;
      }
      if (m) ++diff_px;
      worst = std::max(worst, m);
    }
    const double mse = se / (double(a.size()) / 4 * 3);
    const double total = double(a.size()) / 4;
    char psnr[32];
    if (mse == 0) std::snprintf(psnr, sizeof(psnr), "identical");
    else std::snprintf(psnr, sizeof(psnr), "%.1f", 10 * std::log10(255.0 * 255.0 / mse));
    std::printf("%-24s %8d %11.4f%% %10s\n", n.substr(0, n.size() - 4).c_str(), worst, 100.0 * diff_px / total, psnr);
    worst_all = std::max(worst_all, worst);
  }
  std::printf("worst difference over all cases: %d\n", worst_all);
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  const std::string cmd = argc > 1 ? argv[1] : "";
  if (cmd == "run") return run(argc, argv);
  if (cmd == "compare") return compare(argc, argv);
  std::fprintf(stderr, "usage: framefx_bench run|compare ... (see the top of tests/bench/pass_bench.cpp)\n");
  return 2;
}
