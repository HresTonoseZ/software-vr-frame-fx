// framefx-overlay: SteamVR dashboard panel for FrameFX.
//
//   framefx-overlay              run the dashboard overlay (SteamVR starts it)
//   framefx-overlay --install    register framefx.vrmanifest + auto-launch
//   framefx-overlay --uninstall  unregister it
//   framefx-overlay --apply      push current.json into the layer and exit
//   framefx-overlay --check-shader a.glsl [b.glsl ...]   validate custom shaders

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
#include "preset.h"
#include "shader_manager.h"

namespace {

constexpr const char* kAppKey = "framefx.overlay";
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

int run_utility(bool install, const std::string& manifest) {
  vr::EVRInitError err = vr::VRInitError_None;
  vr::VR_Init(&err, vr::VRApplication_Utility);
  if (err != vr::VRInitError_None) {
    std::fprintf(stderr, "SteamVR is not reachable: %s\n", vr::VR_GetVRInitErrorAsEnglishDescription(err));
    return 1;
  }
  int rc = 0;
  if (install) {
    vr::EVRApplicationError e = vr::VRApplications()->AddApplicationManifest(manifest.c_str(), false);
    if (e != vr::VRApplicationError_None) {
      std::fprintf(stderr, "AddApplicationManifest(%s) failed: %d\n", manifest.c_str(), int(e));
      rc = 1;
    } else {
      e = vr::VRApplications()->SetApplicationAutoLaunch(kAppKey, true);
      if (e != vr::VRApplicationError_None) std::fprintf(stderr, "SetApplicationAutoLaunch failed: %d\n", int(e));
      std::printf("registered %s (auto-launch on)\n", manifest.c_str());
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

void setup_imgui() {
  ImGui::CreateContext();
  ImGuiIO& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = ImVec2(float(kWidth), float(kHeight));

  // Cyrillic needs a real TTF; the default ImGui font is ASCII only.
  const std::string candidates[] = {
      framefx::data_dir() + "/fonts/ui.ttf",
      "/usr/share/fonts/noto/NotoSans-Regular.ttf",
      "/usr/share/fonts/TTF/DejaVuSans.ttf",
      "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
      "/usr/share/fonts/liberation/LiberationSans-Regular.ttf",
      "/usr/share/fonts/TTF/LiberationSans-Regular.ttf",
  };
  bool font = false;
  for (const std::string& f : candidates)
    if (access(f.c_str(), R_OK) == 0 && io.Fonts->AddFontFromFileTTF(f.c_str(), 30.0f, nullptr,
                                                                     io.Fonts->GetGlyphRangesCyrillic())) {
      std::fprintf(stderr, "[framefx-overlay] font %s\n", f.c_str());
      font = true;
      break;
    }
  if (!font) {
    std::fprintf(stderr, "[framefx-overlay] no TTF with Cyrillic found; put one at %s/fonts/ui.ttf\n",
                 framefx::data_dir().c_str());
    ImFontConfig cfg;
    cfg.SizePixels = 26.0f;
    io.Fonts->AddFontDefault(&cfg);
  }

  ImGui::StyleColorsDark();
  ImGuiStyle& st = ImGui::GetStyle();
  st.ScaleAllSizes(1.6f);
  st.WindowRounding = 0;
  st.FrameRounding = 8;
  st.GrabMinSize = 28;
  st.Colors[ImGuiCol_WindowBg] = ImVec4(0.09f, 0.10f, 0.12f, 0.97f);
  ImGui_ImplOpenGL3_Init("#version 300 es");
}

}  // namespace

int main(int argc, char** argv) {
  if (argc >= 2 && std::strcmp(argv[1], "--install") == 0) return run_utility(true, manifest_path(argc, argv));
  if (argc >= 2 && std::strcmp(argv[1], "--uninstall") == 0) return run_utility(false, manifest_path(argc, argv));
  if (argc >= 3 && std::strcmp(argv[1], "--check-shader") == 0) {
    int rc = 0;
    for (int i = 2; i < argc; ++i) rc = std::max(rc, check_shader_file(argv[i]));
    return rc;
  }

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
  setup_imgui();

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
  // GL textures are bottom-up.
  vr::VRTextureBounds_t bounds{0.0f, 1.0f, 1.0f, 0.0f};
  vr::VROverlay()->SetOverlayTextureBounds(overlay, &bounds);

  const char* flip_env = std::getenv("FRAMEFX_MOUSE_FLIP");
  const bool flip_mouse = !(flip_env && *flip_env == '0');
  bool use_raw = std::getenv("FRAMEFX_OVERLAY_RAW") != nullptr;
  std::vector<uint8_t> raw;

  Panel panel(shm);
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
        default:
          break;
      }
      redraw_frames = 3;  // ImGui needs a few frames to settle after input
    }

    const double t = now_s();
    if (panel.tick(t)) redraw_frames = std::max(redraw_frames, 1);

    const bool visible = vr::VROverlay()->IsOverlayVisible(overlay);
    if (visible && redraw_frames > 0) {
      io.DeltaTime = float(std::max(1e-3, t - last));
      last = t;
      ImGui_ImplOpenGL3_NewFrame();
      ImGui::NewFrame();
      panel.draw();
      ImGui::Render();
      gl.bind_target();
      glClearColor(0, 0, 0, 0);
      glClear(GL_COLOR_BUFFER_BIT);
      ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
      glFinish();

      if (!use_raw) {
        vr::Texture_t tex{reinterpret_cast<void*>(uintptr_t(gl.texture())), vr::TextureType_OpenGL,
                          vr::ColorSpace_Auto};
        oe = vr::VROverlay()->SetOverlayTexture(overlay, &tex);
        if (oe != vr::VROverlayError_None) {
          std::fprintf(stderr, "[framefx-overlay] SetOverlayTexture failed (%s), using raw upload\n",
                       vr::VROverlay()->GetOverlayErrorNameFromEnum(oe));
          use_raw = true;
          vr::VRTextureBounds_t straight{0.0f, 0.0f, 1.0f, 1.0f};
          vr::VROverlay()->SetOverlayTextureBounds(overlay, &straight);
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
