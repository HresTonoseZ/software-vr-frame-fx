#include "haptics.h"

#include <cstdio>

#include <openvr.h>

namespace {

struct Feel {
  float seconds, frequency, amplitude;  // laser route
  unsigned short micros;                // pulse route
};

Feel feel(Haptics::Kind k) {
  switch (k) {
    // Close to the SteamOS VR dashboard: a firm hover tick, a strong click.
    case Haptics::Kind::Hover: return {0.020f, 160.0f, 0.70f, 1800};
    case Haptics::Kind::Click: return {0.040f, 180.0f, 1.00f, 3500};
    default: return {0.012f, 200.0f, 0.50f, 1000};
  }
}

}  // namespace

Haptics::~Haptics() { disconnect(); }

bool Haptics::connect() {
  if (connected_) return true;
  vr::EVRInitError err = vr::VRInitError_None;
  vr::VR_Init(&err, vr::VRApplication_Overlay);
  if (err != vr::VRInitError_None) return false;
  connected_ = true;
  std::fprintf(stderr, "[framefx] haptics: connected to SteamVR\n");
  return true;
}

void Haptics::disconnect() {
  if (!connected_) return;
  vr::VR_Shutdown();
  connected_ = false;
  overlay_ = 0;
}

void Haptics::pump(double now_s) {
  if (!connected_) {
    if (now_s < next_try_s_) return;
    next_try_s_ = now_s + 5.0;  // SteamVR may start later
    if (!connect()) return;
  }
  vr::VREvent_t ev;
  while (vr::VRSystem()->PollNextEvent(&ev, sizeof(ev)))
    if (ev.eventType == vr::VREvent_Quit) {  // SteamVR is shutting down: let it go
      disconnect();
      return;
    }
}

bool Haptics::laser_route(Kind kind) {
  if (laser_broken_) return false;
  if (!overlay_) {
    const unsigned long id = app_id_ ? app_id_() : 0;
    if (!id) return false;
    vr::VROverlayHandle_t h = vr::k_ulOverlayHandleInvalid;
    const std::string key = "valve.steam.desktopgame." + std::to_string(id);
    if (vr::VROverlay()->FindOverlay(key.c_str(), &h) != vr::VROverlayError_None) return false;
    overlay_ = h;
  }
  const Feel f = feel(kind);
  const vr::EVROverlayError e = vr::VROverlay()->TriggerLaserMouseHapticVibration(overlay_, f.seconds, f.frequency, f.amplitude);
  if (e != vr::VROverlayError_None) {
    std::fprintf(stderr, "[framefx] haptics: laser route failed (%s), using the pulse route\n",
                 vr::VROverlay()->GetOverlayErrorNameFromEnum(e));
    laser_broken_ = true;
    return false;
  }
  return true;
}

bool Haptics::pulse_route(Kind kind) {
  vr::TrackedDeviceIndex_t dev = vr::VROverlay()->GetPrimaryDashboardDevice();
  if (dev == vr::k_unTrackedDeviceIndexInvalid)
    dev = vr::VRSystem()->GetTrackedDeviceIndexForControllerRole(vr::TrackedControllerRole_RightHand);
  if (dev == vr::k_unTrackedDeviceIndexInvalid) return false;
  vr::VRSystem()->TriggerHapticPulse(dev, 0, feel(kind).micros);
  return true;
}

void Haptics::play(Kind kind, double now_s) {
  if (!connected_) return;
  // Keep pulses at least 15 ms apart (fast slider drags), clicks always go through.
  if (kind != Kind::Click && now_s - last_play_s_ < 0.015) return;
  last_play_s_ = now_s;
  const char* route = laser_route(kind) ? "laser" : pulse_route(kind) ? "pulse" : "none";
  if (route_logged_ != route) {
    std::fprintf(stderr, "[framefx] haptics route: %s\n", route);
    route_logged_ = route;
  }
}
