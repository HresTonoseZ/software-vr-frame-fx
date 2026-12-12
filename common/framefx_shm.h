// Shared state between framefx-panel (writer of params/LUT) and
// VkLayer_framefx inside vrcompositor (reader of params/LUT, writer of stats).
//
// Lives in a file mmap'ed from $XDG_RUNTIME_DIR/framefx/state (tmpfs), so it
// survives overlay restarts but not reboots.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace framefx {

constexpr uint32_t kShmMagic = 0x46584631;  // "FXF1"
constexpr uint32_t kShmVersion = 4;
constexpr int kLutSize = 33;
constexpr size_t kLutTexels = size_t(kLutSize) * kLutSize * kLutSize;

enum ParamFlags : uint32_t {
  kFlagEnabled = 1u << 0,      // 0 = passthrough
  kFlagBypassRight = 1u << 1,  // A/B: leave the right half (right eye) untouched
  kFlagLutIdentity = 1u << 2,  // every colour control neutral (with no other stage: nothing to do)
  kFlagLiteEdges = 1u << 3,    // no deband/sharpening towards the lens edges (changes the picture there)
  kFlagLiteWhenHot = 1u << 4,  // the layer sets kFlagLiteEdges itself while the GPU is hot
};

// Per-frame parameters consumed by the shader. Plain floats, no pointers.
struct Params {
  uint32_t flags = 0;
  float sharpen_strength = 0;       // 0..1
  float sharpen_center_weight = 0;  // 0..1
  float sharpen_anti_halo = 0;      // 0..1
  float deband_strength = 0;        // 0..1
  float dither = 0;                 // 0..1
};

enum LayerStatus : uint32_t {
  kLayerNotSeen = 0,
  kLayerActive = 1,
  kLayerPassthrough = 2,  // kill switch or crash guard: no processing
  kLayerError = 3,        // setup failed for the current swapchain
  kLayerSleeping = 4,     // FrameFX closed or Processing off: no work at all
  kLayerIdle = 5,         // Processing on, but the settings change nothing: no pass
};

// How the last frame was processed (see layer.cpp).
enum PassMode : uint32_t {
  kPassNone = 0,
  kPassInjected = 1,  // inside the compositor's own submit: no extra latency
  kPassSeparate = 2,  // fallback: separate submit right before present
};

struct Stats {
  uint64_t update_ns = 0;  // CLOCK_MONOTONIC when written
  float gpu_ms = 0;        // EMA of the post-process pass GPU time
  uint32_t width = 0, height = 0;
  uint32_t format = 0;     // VkFormat of the swapchain
  uint32_t status = kLayerNotSeen;
  uint32_t pass_mode = kPassNone;
  uint64_t frames = 0;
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

  SeqBlock<Stats> stats;

  // 1 while FrameFX runs with Processing on; 0 otherwise (also after a reboot).
  // At 0 the layer sleeps: the compositor's swapchain is left untouched.
  std::atomic<uint32_t> processing_wanted;
};

static_assert(std::atomic<uint32_t>::is_always_lock_free, "shared-memory atomics must be lock free");

// Maps the shared state, creating and initializing it if needed.
// `init` is called exactly once across processes for a fresh mapping.
// Returns nullptr on failure (errno preserved).
Shm* shm_open_or_create(void (*init)(Shm*, void*), void* user);
void shm_close(Shm* shm);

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

uint64_t monotonic_ns();

inline bool processing_wanted(const Shm* shm) { return shm->processing_wanted.load(std::memory_order_acquire) != 0; }

}  // namespace framefx
