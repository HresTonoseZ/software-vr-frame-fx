#include "framefx_shm.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

namespace framefx {

static std::string state_dir() {
  const char* rt = std::getenv("XDG_RUNTIME_DIR");
  if (rt && *rt) return std::string(rt) + "/framefx";
  return "/tmp/framefx-" + std::to_string(getuid());
}

uint64_t monotonic_ns() {
  timespec ts{};
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return uint64_t(ts.tv_sec) * 1000000000ull + uint64_t(ts.tv_nsec);
}

static void do_init(Shm* shm, void (*init)(Shm*, void*), void* user) {
  shm->version = kShmVersion;
  shm->lut_size = kLutSize;
  if (init) init(shm, user);
  shm->magic.store(kShmMagic, std::memory_order_release);
  shm->init_state.store(2, std::memory_order_release);
}

Shm* shm_open_or_create(void (*init)(Shm*, void*), void* user) {
  const std::string dir = state_dir();
  if (mkdir(dir.c_str(), 0700) != 0 && errno != EEXIST) return nullptr;
  const std::string path = dir + "/state";

  int fd = open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
  if (fd < 0) return nullptr;

  struct stat st {};
  if (fstat(fd, &st) != 0) {
    int e = errno;
    close(fd);
    errno = e;
    return nullptr;
  }
  // A size mismatch means an older/newer layout: start over.
  bool fresh = size_t(st.st_size) != sizeof(Shm);
  if (fresh && (ftruncate(fd, 0) != 0 || ftruncate(fd, sizeof(Shm)) != 0)) {
    int e = errno;
    close(fd);
    errno = e;
    return nullptr;
  }

  void* p = mmap(nullptr, sizeof(Shm), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  int e = errno;
  close(fd);
  if (p == MAP_FAILED) {
    errno = e;
    return nullptr;
  }
  Shm* shm = static_cast<Shm*>(p);  // zero-filled pages are valid atomics

  uint32_t expected = 0;
  if (shm->init_state.compare_exchange_strong(expected, 1, std::memory_order_acq_rel)) {
    do_init(shm, init, user);
  } else if (expected == 1) {
    // Someone else is initializing. Wait up to ~1 s, then assume it died.
    for (int i = 0; i < 100 && shm->init_state.load(std::memory_order_acquire) != 2; ++i)
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    if (shm->init_state.load(std::memory_order_acquire) != 2) do_init(shm, init, user);
  }
  if (shm->magic.load(std::memory_order_acquire) != kShmMagic || shm->version != kShmVersion ||
      shm->lut_size != uint32_t(kLutSize)) {
    do_init(shm, init, user);
  }
  return shm;
}

void shm_close(Shm* shm) {
  if (shm) munmap(shm, sizeof(Shm));
}

void lut_write(Shm* shm, const uint16_t* src) {
  uint32_t s = shm->lut_seq.load(std::memory_order_relaxed);
  shm->lut_seq.store(s + 1, std::memory_order_relaxed);
  std::atomic_thread_fence(std::memory_order_release);
  std::memcpy(shm->lut, src, sizeof(shm->lut));
  shm->lut_generation += 1;
  std::atomic_thread_fence(std::memory_order_release);
  shm->lut_seq.store(s + 2, std::memory_order_release);
}

bool lut_read_if_new(const Shm* shm, uint32_t& known_gen, uint16_t* dst) {
  for (int i = 0; i < 16; ++i) {
    uint32_t s0 = shm->lut_seq.load(std::memory_order_acquire);
    if (s0 & 1u) {
      std::this_thread::yield();
      continue;
    }
    uint32_t gen = shm->lut_generation;
    std::atomic_thread_fence(std::memory_order_acquire);
    if (gen == known_gen) {
      if (shm->lut_seq.load(std::memory_order_relaxed) == s0) return false;
      continue;
    }
    std::memcpy(dst, shm->lut, sizeof(shm->lut));
    std::atomic_thread_fence(std::memory_order_acquire);
    if (shm->lut_seq.load(std::memory_order_relaxed) == s0) {
      known_gen = gen;
      return true;
    }
  }
  return false;  // writer busy; try again next frame
}

bool spv_write(Shm* shm, const uint32_t* words, size_t count) {
  if (count > kMaxSpvWords) return false;
  uint32_t s = shm->spv_seq.load(std::memory_order_relaxed);
  shm->spv_seq.store(s + 1, std::memory_order_relaxed);
  std::atomic_thread_fence(std::memory_order_release);
  if (count) std::memcpy(shm->spv, words, count * sizeof(uint32_t));
  shm->spv_words = uint32_t(count);
  shm->spv_generation += 1;
  std::atomic_thread_fence(std::memory_order_release);
  shm->spv_seq.store(s + 2, std::memory_order_release);
  return true;
}

bool spv_read_if_new(const Shm* shm, uint32_t& known_gen, std::vector<uint32_t>& out) {
  for (int i = 0; i < 16; ++i) {
    uint32_t s0 = shm->spv_seq.load(std::memory_order_acquire);
    if (s0 & 1u) {
      std::this_thread::yield();
      continue;
    }
    const uint32_t gen = shm->spv_generation;
    const uint32_t words = std::min<uint32_t>(shm->spv_words, uint32_t(kMaxSpvWords));
    std::atomic_thread_fence(std::memory_order_acquire);
    if (gen == known_gen) {
      if (shm->spv_seq.load(std::memory_order_relaxed) == s0) return false;
      continue;
    }
    out.assign(shm->spv, shm->spv + words);
    std::atomic_thread_fence(std::memory_order_acquire);
    if (shm->spv_seq.load(std::memory_order_relaxed) == s0) {
      known_gen = gen;
      return true;
    }
  }
  return false;
}

}  // namespace framefx
