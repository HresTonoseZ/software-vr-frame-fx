// framefx-panel: the FrameFX settings window.
//
//   framefx-panel                         open the settings window
//   framefx-panel --apply                 push saved settings into the layer and exit
//   framefx-panel --snapshot out.png [n]  render page n to a PNG (no display needed)
//   framefx-panel service                 keeps the saved settings active while SteamVR
//                                         runs (the "Start with the headset" unit)
//   framefx <command>                     the JSON API (cli.cpp); `framefx` is a link
//                                         to framefx-panel
//
// A normal X11 window: on the Steam Frame, start it from the "+" menu and it
// becomes a panel with the system close and keyboard buttons.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <limits.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include "apply.h"
#include "autostart.h"
#include "cli.h"
#include "framefx_shm.h"
#include "gl_context.h"
#include "haptics.h"
#include "imgui.h"
#include "imgui_impl_opengl3.h"
#include "panel.h"
#include "png_write.h"
#include "preset.h"
#include "x11_window.h"

namespace {

constexpr int kWidth = 1600;
constexpr int kHeight = 1000;
constexpr const char* kTitle = "FrameFX";

double now_s() {
  using namespace std::chrono;
  return duration<double>(steady_clock::now().time_since_epoch()).count();
}

std::string runtime_dir() {
  const char* rt = std::getenv("XDG_RUNTIME_DIR");
  const std::string dir = (rt && *rt) ? std::string(rt) + "/framefx" : "/tmp/framefx-" + std::to_string(getuid());
  framefx::make_dirs(dir);
  return dir;
}

// One running panel per user.
bool take_instance_lock() {
  static const int fd = open((runtime_dir() + "/panel.lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
  return fd >= 0 && flock(fd, LOCK_EX | LOCK_NB) == 0;  // fd stays open for the process lifetime
}

// For the API: is a window open right now? (Takes and drops the lock.)
bool window_open() {
  const int fd = open((runtime_dir() + "/panel.lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
  if (fd < 0) return false;
  const bool free = flock(fd, LOCK_EX | LOCK_NB) == 0;
  close(fd);
  return !free;
}

std::string exe_dir() {
  char buf[PATH_MAX];
  const ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
  if (n <= 0) return ".";
  buf[n] = 0;
  std::string p(buf);
  return p.substr(0, p.rfind('/'));
}

// SIGTERM / SIGINT / SIGHUP (pkill, logout, the updater) close the window like
// its close button, so the layer is always put to sleep.
std::atomic<bool> g_stop{false};
void on_signal(int) { g_stop = true; }

// The open window's X id, so a second launch can replace it.
std::string window_file() { return runtime_dir() + "/panel.window"; }

void remember_window(unsigned long id) {
  if (FILE* f = std::fopen(window_file().c_str(), "w")) {
    std::fprintf(f, "%lu\n", id);
    std::fclose(f);
  }
}

// The window bar's close button only hides the panel, so a panel may still be
// running unseen. Launching again closes it and opens a fresh, visible one.
bool replace_running_panel() {
  unsigned long id = 0;
  if (FILE* f = std::fopen(window_file().c_str(), "r")) {
    if (std::fscanf(f, "%lu", &id) != 1) id = 0;
    std::fclose(f);
  }
  if (id) X11Window::request_close(id);
  for (int i = 0; i < 40; ++i) {  // up to 4 s for it to exit
    if (take_instance_lock()) return true;
    usleep(100 * 1000);
  }
  std::fprintf(stderr, "[framefx] the panel is already open\n");
  return false;
}

std::string first_readable(const std::vector<std::string>& paths) {
  for (const std::string& p : paths)
    if (!p.empty() && access(p.c_str(), R_OK) == 0) return p;
  return "";
}

// Fonts: the Steam client's own UI font when available, so the panel matches
// SteamOS; otherwise a system sans.
UiFonts setup_imgui(int width, int height) {
  ImGui::CreateContext();
  ImGuiIO& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = ImVec2(float(width), float(height));

  const std::string home = std::getenv("HOME") ? std::getenv("HOME") : "";
  const std::string steam_fonts = home + "/.local/share/Steam/clientui/fonts/";
  const std::string regular = first_readable({
      steam_fonts + "GoNotoKurrent-Regular.ttf",
      "/usr/share/fonts/noto/NotoSans-Regular.ttf",
      "/usr/share/fonts/TTF/DejaVuSans.ttf",
      "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
      "/usr/share/fonts/Adwaita/AdwaitaSans-Regular.ttf",
  });
  std::string bold = first_readable({
      steam_fonts + "GoNotoKurrent-Bold.ttf",
      "/usr/share/fonts/noto/NotoSans-Bold.ttf",
      "/usr/share/fonts/TTF/DejaVuSans-Bold.ttf",
      "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
  });
  if (bold.empty()) bold = regular;

  // Latin plus Cyrillic, so preset names typed in either display.
  const ImWchar* ranges = io.Fonts->GetGlyphRangesCyrillic();
  UiFonts fonts;
  if (!regular.empty()) {
    fonts.regular = io.Fonts->AddFontFromFileTTF(regular.c_str(), 30.0f, nullptr, ranges);
    fonts.bold = io.Fonts->AddFontFromFileTTF(bold.c_str(), 30.0f, nullptr, ranges);
    fonts.title = io.Fonts->AddFontFromFileTTF(bold.c_str(), 46.0f, nullptr, ranges);
    fonts.small = io.Fonts->AddFontFromFileTTF(regular.c_str(), 24.0f, nullptr, ranges);
  }
  if (!fonts.regular || !fonts.bold || !fonts.title || !fonts.small) {
    std::fprintf(stderr, "[framefx] no TrueType font found, using the built-in one\n");
    io.Fonts->Clear();
    ImFontConfig cfg;
    cfg.SizePixels = 26.0f;
    fonts.regular = fonts.bold = fonts.title = fonts.small = io.Fonts->AddFontDefault(&cfg);
  }
  io.FontDefault = fonts.regular;

  ImGui::StyleColorsDark();
  ImGuiStyle& st = ImGui::GetStyle();
  st.ScrollbarSize = 12;
  st.ScrollbarRounding = 6;
  st.Colors[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
  st.Colors[ImGuiCol_ScrollbarGrab] = ImVec4(1, 1, 1, 0.15f);
  st.Colors[ImGuiCol_ScrollbarGrabHovered] = ImVec4(1, 1, 1, 0.25f);
  st.Colors[ImGuiCol_ScrollbarGrabActive] = ImVec4(0.10f, 0.62f, 1.0f, 1.0f);
  st.Colors[ImGuiCol_TextSelectedBg] = ImVec4(0.10f, 0.62f, 1.0f, 0.35f);
  ImGui_ImplOpenGL3_Init("#version 300 es");
  return fonts;
}

void render(Panel& panel, int width, int height, float dt) {
  ImGuiIO& io = ImGui::GetIO();
  io.DisplaySize = ImVec2(float(width), float(height));
  io.DeltaTime = dt;
  ImGui_ImplOpenGL3_NewFrame();
  ImGui::NewFrame();
  panel.draw();
  ImGui::Render();
  glViewport(0, 0, width, height);
  glClearColor(0, 0, 0, 1);
  glClear(GL_COLOR_BUFFER_BIT);
  ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
}

int run_snapshot(framefx::Shm* shm, const std::string& out, int page) {
  GlContext gl;
  if (!gl.init(kWidth, kHeight)) return 1;
  UiFonts fonts = setup_imgui(kWidth, kHeight);
  Panel panel(shm, fonts, exe_dir());
  panel.set_preview(true);
  panel.set_page(std::clamp(page, 0, Panel::page_count() - 1));
  gl.bind_target();
  for (int i = 0; i < 3; ++i) render(panel, kWidth, kHeight, 1.0f / 60.0f);  // let layout settle
  glFinish();
  std::vector<uint8_t> rgba;
  gl.read_rgba_top_down(rgba);
  const bool ok = write_png(out, rgba, kWidth, kHeight);
  std::fprintf(stderr, ok ? "[framefx] wrote %s\n" : "[framefx] cannot write %s\n", out.c_str());
  ImGui_ImplOpenGL3_Shutdown();
  ImGui::DestroyContext();
  gl.shutdown();
  return ok ? 0 : 1;
}

int run_window(framefx::Shm* shm) {
  // Launched from the desktop: open in VR, on the headset's panel.
  if (autostart::hand_over_to_vr(exe_dir() + "/framefx-panel")) return 0;
  if (!take_instance_lock() && !replace_running_panel()) return 0;
  struct sigaction sa {};
  sa.sa_handler = on_signal;
  sigaction(SIGTERM, &sa, nullptr);
  sigaction(SIGINT, &sa, nullptr);
  sigaction(SIGHUP, &sa, nullptr);
  X11Window win;
  if (!win.open(kWidth, kHeight, kTitle)) return 1;
  remember_window(win.id());
  UiFonts fonts = setup_imgui(win.width(), win.height());
  Panel panel(shm, fonts, exe_dir());

  Haptics haptics([&win]() -> unsigned long {
    if (const unsigned long id = win.steam_app_id()) return id;
    const char* env = std::getenv("SteamGameId");  // set by Steam for shortcuts it launches
    return env ? std::strtoul(env, nullptr, 10) : 0;
  }, kTitle);
  panel.set_feedback([&haptics](Panel::Feedback f) {
    haptics.play(f == Panel::Feedback::Step   ? Haptics::Kind::Sliding
                 : f == Panel::Feedback::Edge ? Haptics::Kind::SlidingEdge
                                              : Haptics::Kind::ButtonEnter);
  });

  int redraw_frames = 3;
  double last = now_s();
  while (!panel.wants_quit() && !g_stop) {
    bool input = false;
    if (!win.pump(ImGui::GetIO(), &input)) break;
    if (input) redraw_frames = 3;  // ImGui needs a few frames to settle after input
    const double t = now_s();
    haptics.pump(t);
    if (panel.tick(t)) redraw_frames = std::max(redraw_frames, 1);
    if (redraw_frames > 0) {
      render(panel, win.width(), win.height(), float(std::max(1e-3, t - last)));
      win.swap();
      last = t;
      --redraw_frames;
    } else {
      win.wait(100);  // idle: wake on input, or every 100 ms for status updates
    }
  }

  panel.save_now();  // a change made just before closing is kept
  // FrameFX closed: off until the next start (autostart only opens the window),
  // and the layer goes to sleep.
  autostart::stop_service("framefx");
  shm->processing_wanted.store(0, std::memory_order_release);
  unlink(window_file().c_str());
  ImGui_ImplOpenGL3_Shutdown();
  ImGui::DestroyContext();
  win.close();
  return 0;
}

long long state_mtime() {
  struct stat st;
  if (stat(framefx::state_file().c_str(), &st) != 0) return 0;
  return (long long)st.st_mtim.tv_sec * 1000000000LL + st.st_mtim.tv_nsec;
}

// "Start with the headset": runs while SteamVR runs. With the window closed it
// keeps the saved settings in the layer (and follows API changes); the window
// takes over while it is open.
int run_service(framefx::Shm* shm) {
  if (!autostart::take_lock("framefx", "service.lock")) return 0;
  struct sigaction sa {};
  sa.sa_handler = on_signal;
  sigaction(SIGTERM, &sa, nullptr);
  sigaction(SIGINT, &sa, nullptr);
  sigaction(SIGHUP, &sa, nullptr);
  std::thread([] { autostart::open_window("framefx", exe_dir() + "/framefx-panel"); }).detach();
  framefx::StateApplier applier;
  long long applied = -1;
  bool had_window = true;
  while (!g_stop) {
    const bool win = window_open();
    if (!win) {
      const long long m = state_mtime();
      if (m != applied || had_window) {
        applied = m;
        const framefx::RuntimeState s = framefx::load_state_or_default();
        applier.apply(shm, s, true);
        shm->processing_wanted.store(s.enabled ? 1u : 0u, std::memory_order_release);
      }
    }
    had_window = win;
    usleep(250 * 1000);
  }
  if (!window_open()) shm->processing_wanted.store(0, std::memory_order_release);
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  autostart::use_main_session();  // before the shared state is mapped
  framefx::Shm* shm = framefx::shm_open_or_create(framefx::shm_init_from_saved_state, nullptr);
  if (!shm) {
    std::perror("[framefx] shared state");
    return 1;
  }
  int rc = 0;
  if (argc >= 2 && std::strcmp(argv[1], "service") == 0) {
    rc = run_service(shm);
  } else if (argc >= 2 && is_cli_command(argv[1])) {
    rc = run_cli(argc, argv, shm, window_open());
  } else if (argc >= 2 && std::strcmp(argv[1], "--apply") == 0) {
    framefx::StateApplier a;
    a.apply(shm, framefx::load_state_or_default(), true);
  } else if (argc >= 3 && std::strcmp(argv[1], "--snapshot") == 0) {
    rc = run_snapshot(shm, argv[2], argc >= 4 ? std::atoi(argv[3]) : 0);
  } else {
    rc = run_window(shm);
  }
  framefx::shm_close(shm);
  return rc;
}
