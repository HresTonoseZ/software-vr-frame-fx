// Controller haptic ticks for the settings window, through the installed
// SteamVR runtime (OpenVR). Two routes, picked at runtime:
//  1. IVROverlay::TriggerLaserMouseHapticVibration on the panel overlay that
//     gamescope created for this window: vibrates the controller whose laser
//     points at it.
//  2. Fallback: IVRSystem::TriggerHapticPulse on the dashboard controller.
// Without SteamVR (e.g. Desktop Mode) everything is a no-op.
#pragma once

#include <cstdint>
#include <functional>
#include <string>

class Haptics {
 public:
  enum class Kind { Hover, Click, Step };

  // `app_id` returns the Steam app id gamescope gave the window (0 if unknown).
  explicit Haptics(std::function<unsigned long()> app_id) : app_id_(std::move(app_id)) {}
  ~Haptics();

  void pump(double now_s);  // call every loop iteration: (re)connects, drains events
  void play(Kind kind, double now_s);

 private:
  bool connect();
  void disconnect();
  bool laser_route(Kind kind);
  bool pulse_route(Kind kind);

  std::function<unsigned long()> app_id_;
  bool connected_ = false;
  double next_try_s_ = 0;
  double last_play_s_ = -1;
  uint64_t overlay_ = 0;     // vr::VROverlayHandle_t of our panel
  bool laser_broken_ = false;  // the laser route returned an error once
  std::string route_logged_;
};
