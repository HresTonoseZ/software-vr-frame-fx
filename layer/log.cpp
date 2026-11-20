#include "log.h"

#include <cstdarg>
#include <cstdio>
#include <ctime>
#include <mutex>
#include <string>

#include <sys/stat.h>
#include <unistd.h>

#include "preset.h"

namespace fx {

static std::mutex g_log_mtx;
static FILE* g_log = nullptr;
static bool g_log_tried = false;

static FILE* log_file() {
  if (g_log_tried) return g_log;
  g_log_tried = true;
  const std::string dir = framefx::log_dir();
  if (!framefx::make_dirs(dir)) return nullptr;
  const std::string path = dir + "/layer.log";
  struct stat st {};
  const bool too_big = stat(path.c_str(), &st) == 0 && st.st_size > 1024 * 1024;
  g_log = std::fopen(path.c_str(), too_big ? "w" : "a");
  return g_log;
}

void log_msg(const char* fmt, ...) {
  char msg[1024];
  va_list ap;
  va_start(ap, fmt);
  std::vsnprintf(msg, sizeof(msg), fmt, ap);
  va_end(ap);

  char ts[32];
  std::time_t now = std::time(nullptr);
  std::tm tm{};
  localtime_r(&now, &tm);
  std::strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", &tm);

  std::lock_guard<std::mutex> lock(g_log_mtx);
  std::fprintf(stderr, "[framefx] %s\n", msg);
  if (FILE* f = log_file()) {
    std::fprintf(f, "%s [%d] %s\n", ts, int(getpid()), msg);
    std::fflush(f);
  }
}

}  // namespace fx
