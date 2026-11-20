// Shared state between framefx-overlay (writer of params/LUT) and
// VkLayer_framefx inside vrcompositor (reader of params/LUT, writer of stats).
//
// Lives in a file mmap'ed from $XDG_RUNTIME_DIR/framefx/state (tmpfs), so it
// survives overlay restarts but not reboots, and is visible inside Steam
// Runtime containers (they share /run/user/<uid>).
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace framefx {

constexpr uint32_t kShmMagic = 0x46584631;  // "FXF1"
constexpr uint32_t kShmVersion = 2;
constexpr int kLutSize = 33;
constexpr size_t kLutTexels = size_t(kLutSize) * kLutSize * kLutSize;
constexpr int kMaxUserParams = 64;             // floats shared by all custom shaders
constexpr size_t kMaxSpvWords = 128 * 1024;    // 512 KiB of SPIR-V

enum ParamFlags : uint32_t {
  kFlagEnabled = 1u << 0,      // 0 = passthrough
  kFlagBypassRight = 1u << 1,  // A/B: leave the right half (right eye) untouched
};

// Per-frame parameters consumed by the shader. Plain floats, no pointers.
struct Params {
  uint32_t flags = 0;
  float sharpen_strength = 0;       // 0..1
  float sharpen_center_weight = 0;  // 0..1
  float sharpen_anti_halo = 0;      // 0..1
  float deband_strength = 0;        // 0..1
  float dither = 0;                 // 0..1
  float user[kMaxUserParams] = {};  // custom shader parameters (layout set by the overlay)
};

enum ShaderStatus : uint32_t {
  kShaderBuiltin = 0,   // the built-in pass, no custom shaders
  kShaderCustom = 1,    // the overlay-generated chain is running
  kShaderRejected = 2,  // the chain failed to load; built-in pass is used
};

enum LayerStatus : uint32_t {
  kLayerNotSeen = 0,
  kLayerActive = 1,
  kLayerPassthrough = 2,   // kill switch or crash guard: no processing
  kLayerError = 3,         // setup failed for the current swapchain
};

struct Stats {
  uint64_t update_ns = 0;  // CLOCK_MONOTONIC when written
  float gpu_ms = 0;        // EMA of the post-process pass GPU time
  uint32_t width = 0, height = 0;
  uint32_t format = 0;     // VkFormat of the swapchain
  uint32_t status = kLayerNotSeen;
  uint64_t frames = 0;
  uint32_t shader_status = kShaderBuiltin;
  uint32_t shader_generation = 0;  // spv_generation the layer last acted on
};

// Seqlock-protected block. Writers: seq odd while writing. Readers retry
// until they see the same even seq before and after copying.
template <typename T>
struct SeqBlock {
  std::atomic<uint32_t> seq{0};
  T data;
};

struct Shm {
  std::atomic<uint32_t> magic;
  std::atomic<uint32_t> init_state;  // 0 = fresh, 1 = initializing, 2 = ready
  uint32_t version;
  uint32_t lut_size;

  SeqBlock<Params> params;

  // LUT: kLutTexels RGBA texels, IEEE half floats, red fastest.
  std::atomic<uint32_t> lut_seq;
  uint32_t lut_generation;  // bumps on every new LUT (read under lut_seq)
  uint16_t lut[kLutTexels * 4];

  // Fragment shader for the post-process pass, compiled by the overlay from
  // shaders/framefx.frag plus the user's custom shaders. spv_words == 0 means
  // "use the shader built into the layer".
  std::atomic<uint32_t> spv_seq;
  uint32_t spv_generation;
  uint32_t spv_words;
  uint32_t spv[kMaxSpvWords];

  SeqBlock<Stats> stats;
};

static_assert(std::atomic<uint32_t>::is_always_lock_free,
              "shared-memory atomics must be lock free");

// Maps the shared state, creating and initializing it if needed.
// `init` is called exactly once across processes for a fresh mapping.
// Returns nullptr on failure (errno preserved).
Shm* shm_open_or_create(void (*init)(Shm*, void*), void* user);
void shm_close(Shm* shm);

// Seqlock helpers.
template <typename T>
void seq_write(SeqBlock<T>& b, const T& v) {
  uint32_t s = b.seq.load(std::memory_order_relaxed);
  b.seq.store(s + 1, std::memory_order_relaxed);
  std::atomic_thread_fence(std::memory_order_release);
  b.data = v;
  std::atomic_thread_fence(std::memory_order_release);
  b.seq.store(s + 2, std::memory_order_release);
}

template <typename T>
bool seq_read(const SeqBlock<T>& b, T& out, int max_tries = 64) {
  for (int i = 0; i < max_tries; ++i) {
    uint32_t s0 = b.seq.load(std::memory_order_acquire);
    if (s0 & 1u) continue;
    out = b.data;
    std::atomic_thread_fence(std::memory_order_acquire);
    if (b.seq.load(std::memory_order_relaxed) == s0) return true;
  }
  return false;
}

// LUT write/read under lut_seq. `src`/`dst` hold kLutTexels*4 halves.
void lut_write(Shm* shm, const uint16_t* src);
// Copies the LUT if its generation differs from `known_gen`.
// Returns true and updates known_gen when a new LUT was copied.
bool lut_read_if_new(const Shm* shm, uint32_t& known_gen, uint16_t* dst);

// Custom fragment shader. count == 0 switches back to the built-in shader.
// Returns false if the blob is too large.
bool spv_write(Shm* shm, const uint32_t* words, size_t count);
// Copies the shader if its generation differs from `known_gen` (out may end
// up empty = built-in). Returns true when something new was copied.
bool spv_read_if_new(const Shm* shm, uint32_t& known_gen, std::vector<uint32_t>& out);

uint64_t monotonic_ns();

}  // namespace framefx
