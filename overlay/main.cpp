// framefx-overlay: SteamVR dashboard panel for FrameFX.
//
//   framefx-overlay                      run the dashboard panel
//   framefx-overlay --install [manifest] register the panel with SteamVR (no auto-launch)
//   framefx-overlay --uninstall [manifest]
//   framefx-overlay --apply              push saved settings into the layer and exit
//   framefx-overlay --snapshot out.png [page]   render the panel to a PNG (no SteamVR needed)

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

#include <openvr.h>

#include "apply.h"
#include "framefx_shm.h"
#include "gl_context.h"
#include "imgui.h"
#include "imgui_impl_opengl3.h"
#include "panel.h"
#include "png_write.h"
#include "preset.h"

namespace {

constexpr const char* kOverlayKey = "framefx.dashboard";
constexpr int kWidth = 1600;
constexpr int kHeight = 1000;

double now_s() {
  using namespace std::chrono;
  return duration<double>(steady_clock::now().time_since_epoch()).count();
}

std::string manifest_path(int argc, char** argv) {
  if (argc >= 3) return argv[2];
  return framefx::data_dir() + "/framefx.vrmanifest";
}

// Registers/unregisters the panel. Deliberately no auto-launch: the user
// starts the panel themselves.
int run_utility(bool install, const std::string& manifest) {
  vr::EVRInitError err = vr::VRInitError_None;
  vr::VR_Init(&err, vr::VRApplication_Utility);
  if (err != vr::VRInitError_None) {
    std::fprintf(stderr, "SteamVR is not reachable: %s\n", vr::VR_GetVRInitErrorAsEnglishDescription(err));
    return 1;
  }
  int rc = 0;
  if (install) {
    const vr::EVRApplicationError e = vr::VRApplications()->AddApplicationManifest(manifest.c_str(), false);
    if (e != vr::VRApplicationError_None) {
      std::fprintf(stderr, "AddApplicationManifest(%s) failed: %d\n", manifest.c_str(), int(e));
      rc = 1;
    } else {
      std::printf("registered %s\n", manifest.c_str());
    }
  } else {
    vr::VRApplications()->RemoveApplicationManifest(manifest.c_str());
    std::printf("unregistered %s\n", manifest.c_str());
  }
  vr::VR_Shutdown();
  return rc;
}

// One running overlay per user.
bool take_instance_lock() {
  const char* rt = std::getenv("XDG_RUNTIME_DIR");
  std::string dir = (rt && *rt) ? std::string(rt) + "/framefx" : "/tmp/framefx-" + std::to_string(getuid());
  framefx::make_dirs(dir);
  int fd = open((dir + "/overlay.lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
  return fd >= 0 && flock(fd, LOCK_EX | LOCK_NB) == 0;  // fd stays open for the process lifetime
}

std::string first_readable(const std::vector<std::string>& paths) {
  for (const std::string& p : paths)
    if (!p.empty() && access(p.c_str(), R_OK) == 0) return p;
  return "";
}

// Fonts: the Steam client's own UI font when available, so the panel matches
// SteamOS; otherwise a system sans with Cyrillic.
UiFonts setup_imgui() {
  ImGui::CreateContext();
  ImGuiIO& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = ImVec2(float(kWidth), float(kHeight));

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

  // Latin plus Cyrillic, so preset names typed in any of them display.
  const ImWchar* ranges = io.Fonts->GetGlyphRangesCyrillic();

  UiFonts fonts;
  if (!regular.empty()) {
    std::fprintf(stderr, "[framefx-overlay] font %s\n", regular.c_str());
    fonts.regular = io.Fonts->AddFontFromFileTTF(regular.c_str(), 30.0f, nullptr, ranges);
    fonts.bold = io.Fonts->AddFontFromFileTTF(bold.c_str(), 30.0f, nullptr, ranges);
    fonts.title = io.Fonts->AddFontFromFileTTF(bold.c_str(), 46.0f, nullptr, ranges);
    fonts.small = io.Fonts->AddFontFromFileTTF(regular.c_str(), 24.0f, nullptr, ranges);
  }
  if (!fonts.regular || !fonts.bold || !fonts.title || !fonts.small) {
    std::fprintf(stderr, "[framefx-overlay] no TTF with Cyrillic found, using the built-in font\n");
    io.Fonts->Clear();
    ImFontConfig cfg;
    cfg.SizePixels = 26.0f;
    fonts.regular = fonts.bold = fonts.title = fonts.small = io.Fonts->AddFontDefault(&cfg);
  }
  io.FontDefault = fonts.regular;

  ImGui::StyleColorsDark();
  ImGuiStyle& st = ImGui::GetStyle();
  st.ScrollbarSize = 10;
  st.ScrollbarRounding = 5;
  st.Colors[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
  st.Colors[ImGuiCol_ScrollbarGrab] = ImVec4(1, 1, 1, 0.15f);
  st.Colors[ImGuiCol_ScrollbarGrabHovered] = ImVec4(1, 1, 1, 0.25f);
  st.Colors[ImGuiCol_ScrollbarGrabActive] = ImVec4(0.10f, 0.62f, 1.0f, 1.0f);
  ImGui_ImplOpenGL3_Init("#version 300 es");
  return fonts;
}

void render_frame(GlContext& gl, Panel& panel, float dt) {
  ImGui::GetIO().DeltaTime = dt;
  ImGui_ImplOpenGL3_NewFrame();
  ImGui::NewFrame();
  panel.draw();
  ImGui::Render();
  gl.bind_target();
  glClearColor(0, 0, 0, 0);
  glClear(GL_COLOR_BUFFER_BIT);
  ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
  glFinish();
}

int run_snapshot(framefx::Shm* shm, const std::string& out, int page) {
  GlContext gl;
  if (!gl.init(kWidth, kHeight)) return 1;
  UiFonts fonts = setup_imgui();
  Panel panel(shm, fonts);
  panel.set_page(std::clamp(page, 0, Panel::page_count() - 1));
  for (int i = 0; i < 3; ++i) render_frame(gl, panel, 1.0f / 60.0f);  // let layout settle
  std::vector<uint8_t> rgba;
  gl.read_rgba_top_down(rgba);
  const bool ok = write_png(out, rgba, kWidth, kHeight);
  std::fprintf(stderr, ok ? "[framefx-overlay] wrote %s\n" : "[framefx-overlay] cannot write %s\n", out.c_str());
  ImGui_ImplOpenGL3_Shutdown();
  ImGui::DestroyContext();
  gl.shutdown();
  return ok ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc >= 2 && std::strcmp(argv[1], "--install") == 0) return run_utility(true, manifest_path(argc, argv));
  if (argc >= 2 && std::strcmp(argv[1], "--uninstall") == 0) return run_utility(false, manifest_path(argc, argv));

  framefx::Shm* shm = framefx::shm_open_or_create(framefx::shm_init_from_saved_state, nullptr);
  if (!shm) {
    std::perror("[framefx-overlay] shared state");
    return 1;
  }
  if (argc >= 2 && std::strcmp(argv[1], "--apply") == 0) {
    framefx::StateApplier a;
    a.apply(shm, framefx::load_state_or_default(), true);
    return 0;
  }
  if (argc >= 3 && std::strcmp(argv[1], "--snapshot") == 0)
    return run_snapshot(shm, argv[2], argc >= 4 ? std::atoi(argv[3]) : 0);

  if (!take_instance_lock()) {
    std::fprintf(stderr, "[framefx-overlay] already running\n");
    return 0;
  }

  vr::EVRInitError err = vr::VRInitError_None;
  vr::VR_Init(&err, vr::VRApplication_Overlay);
  if (err != vr::VRInitError_None) {
    std::fprintf(stderr, "[framefx-overlay] VR_Init: %s\n", vr::VR_GetVRInitErrorAsEnglishDescription(err));
    return 1;
  }

  GlContext gl;
  if (!gl.init(kWidth, kHeight)) {
    vr::VR_Shutdown();
    return 1;
  }
  UiFonts fonts = setup_imgui();

  vr::VROverlayHandle_t overlay = vr::k_ulOverlayHandleInvalid, thumb = vr::k_ulOverlayHandleInvalid;
  vr::EVROverlayError oe = vr::VROverlay()->CreateDashboardOverlay(kOverlayKey, "FrameFX", &overlay, &thumb);
  if (oe != vr::VROverlayError_None) {
    std::fprintf(stderr, "[framefx-overlay] CreateDashboardOverlay: %s\n", vr::VROverlay()->GetOverlayErrorNameFromEnum(oe));
    vr::VR_Shutdown();
    return 1;
  }
  const std::string icon = framefx::data_dir() + "/icon.png";
  vr::VROverlay()->SetOverlayFromFile(thumb, icon.c_str());
  vr::VROverlay()->SetOverlayWidthInMeters(overlay, 2.4f);
  vr::VROverlay()->SetOverlayInputMethod(overlay, vr::VROverlayInputMethod_Mouse);
  vr::VROverlay()->SetOverlayFlag(overlay, vr::VROverlayFlags_SendVRSmoothScrollEvents, true);
  vr::HmdVector2_t scale{{float(kWidth), float(kHeight)}};
  vr::VROverlay()->SetOverlayMouseScale(overlay, &scale);
  // The GL texture is shown the right way up as is (checked on the headset;
  // flipping the bounds turned the panel upside down).
  vr::VRTextureBounds_t bounds{0.0f, 0.0f, 1.0f, 1.0f};
  vr::VROverlay()->SetOverlayTextureBounds(overlay, &bounds);

  const char* flip_env = std::getenv("FRAMEFX_MOUSE_FLIP");
  const bool flip_mouse = !(flip_env && *flip_env == '0');
  bool use_raw = std::getenv("FRAMEFX_OVERLAY_RAW") != nullptr;
  std::vector<uint8_t> raw;

  Panel panel(shm, fonts);
  // Preset names are typed on SteamVR's own keyboard; the result arrives as an overlay event.
  panel.set_text_request([overlay](const std::string& prompt, const std::string& initial) {
    return vr::VROverlay()->ShowKeyboardForOverlay(overlay, vr::k_EGamepadTextInputModeNormal,
                                                   vr::k_EGamepadTextInputLineModeSingleLine, 0, prompt.c_str(), 40,
                                                   initial.c_str(), 0) == vr::VROverlayError_None;
  });
  int redraw_frames = 3;
  double last = now_s();
  bool running = true;

  while (running) {
    vr::VREvent_t ev;
    while (vr::VRSystem()->PollNextEvent(&ev, sizeof(ev)))
      if (ev.eventType == vr::VREvent_Quit) running = false;

    ImGuiIO& io = ImGui::GetIO();
    while (vr::VROverlay()->PollNextOverlayEvent(overlay, &ev, sizeof(ev))) {
      switch (ev.eventType) {
        case vr::VREvent_MouseMove: {
          const float y = flip_mouse ? float(kHeight) - ev.data.mouse.y : ev.data.mouse.y;
          io.AddMousePosEvent(ev.data.mouse.x, y);
          break;
        }
        case vr::VREvent_MouseButtonDown:
        case vr::VREvent_MouseButtonUp: {
          const int b = ev.data.mouse.button == vr::VRMouseButton_Right ? 1
                        : ev.data.mouse.button == vr::VRMouseButton_Middle ? 2
                                                                           : 0;
          io.AddMouseButtonEvent(b, ev.eventType == vr::VREvent_MouseButtonDown);
          break;
        }
        case vr::VREvent_ScrollSmooth:
          io.AddMouseWheelEvent(ev.data.scroll.xdelta, ev.data.scroll.ydelta);
          break;
        case vr::VREvent_KeyboardDone: {
          char text[256] = {};
          vr::VROverlay()->GetKeyboardText(text, sizeof(text));
          panel.on_text_entered(text);
          break;
        }
        case vr::VREvent_KeyboardClosed:
          panel.on_text_cancelled();
          break;
        default:
          break;
      }
      redraw_frames = 3;  // ImGui needs a few frames to settle after input
    }

    const double t = now_s();
    if (panel.tick(t)) redraw_frames = std::max(redraw_frames, 1);

    const bool visible = vr::VROverlay()->IsOverlayVisible(overlay);
    if (visible && redraw_frames > 0) {
      render_frame(gl, panel, float(std::max(1e-3, t - last)));
      last = t;
      if (!use_raw) {
        vr::Texture_t tex{reinterpret_cast<void*>(uintptr_t(gl.texture())), vr::TextureType_OpenGL,
                          vr::ColorSpace_Auto};
        oe = vr::VROverlay()->SetOverlayTexture(overlay, &tex);
        if (oe != vr::VROverlayError_None) {
          std::fprintf(stderr, "[framefx-overlay] SetOverlayTexture failed (%s), using raw upload\n",
                       vr::VROverlay()->GetOverlayErrorNameFromEnum(oe));
          use_raw = true;
        }
      }
      if (use_raw) {
        gl.read_rgba_top_down(raw);
        vr::VROverlay()->SetOverlayRaw(overlay, raw.data(), uint32_t(kWidth), uint32_t(kHeight), 4);
      }
      --redraw_frames;
    } else if (!visible) {
      redraw_frames = 3;  // draw fresh when the panel opens
    }

    std::this_thread::sleep_for(std::chrono::milliseconds(visible ? 11 : 100));
  }

  ImGui_ImplOpenGL3_Shutdown();
  ImGui::DestroyContext();
  gl.shutdown();
  vr::VR_Shutdown();
  framefx::shm_close(shm);
  return 0;
}
