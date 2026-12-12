// Preset model (mirrors presets/schema.json), slider ranges and the runtime state file.
#pragma once

#include <array>
#include <string>

#include "framefx_shm.h"

namespace framefx {

// Allowed range and neutral value of a control. The single source of truth for
// clamping, the panel sliders and presets/schema.json.
struct Range {
  float lo, hi, neutral;
};

namespace ranges {
constexpr Range kSharpen{0.0f, 3.0f, 0.0f};
constexpr Range kCenterWeight{0.0f, 1.0f, 0.0f};
constexpr Range kAntiHalo{0.0f, 1.0f, 0.0f};
constexpr Range kBlack{0.0f, 0.25f, 0.0f};
constexpr Range kWhite{0.75f, 1.0f, 1.0f};
constexpr Range kGamma{0.4f, 2.5f, 1.0f};
constexpr Range kExposure{-3.0f, 3.0f, 0.0f};
constexpr Range kContrast{-1.0f, 2.0f, 0.0f};
constexpr Range kSaturation{-1.0f, 2.0f, 0.0f};
constexpr Range kVibrance{-1.0f, 2.0f, 0.0f};
constexpr Range kTemperature{-2.0f, 2.0f, 0.0f};
constexpr Range kTint{-2.0f, 2.0f, 0.0f};
constexpr Range kBlueFilter{0.0f, 1.0f, 0.0f};
constexpr Range kLift{-0.3f, 0.3f, 0.0f};
constexpr Range kToneGamma{0.4f, 2.5f, 1.0f};
constexpr Range kGain{0.4f, 2.5f, 1.0f};
constexpr Range kDeband{0.0f, 2.0f, 0.0f};
constexpr Range kDither{0.0f, 2.0f, 0.0f};
}  // namespace ranges

struct Preset {
  std::string name = "Untitled";
  std::string description;

  struct {
    float strength = 0, center_weight = 0, anti_halo = 0;
  } sharpen;
  struct {
    float black = 0, white = 1, gamma = 1;
  } levels;
  struct {
    float exposure = 0, contrast = 0, saturation = 0, vibrance = 0;
    float temperature = 0, tint = 0, blue_filter = 0;
  } color;
  struct {
    std::array<float, 3> lift{0, 0, 0};
    std::array<float, 3> gamma{1, 1, 1};
    std::array<float, 3> gain{1, 1, 1};
  } tone;
  struct {
    float strength = 0, dither = 0;
  } deband;
};

// True when two presets produce the same image (name and description ignored).
bool same_settings(const Preset& a, const Preset& b);
// True when every colour control is neutral (the LUT is the identity).
bool colour_is_neutral(const Preset& p);
// True when the preset leaves the image exactly as it is (nothing for the layer to do).
bool changes_nothing(const Preset& p);

// Everything the panel persists between runs (~/.local/share/framefx/user/current.json).
struct RuntimeState {
  bool enabled = true;
  bool bypass_right = false;  // A/B comparison
  // Lighter work, both off by default (they change the picture at the lens
  // edges): always, or only while the GPU is hot.
  bool lite_edges = false;
  bool lite_when_hot = false;
  std::string preset_file;    // file the settings came from (to show "modified")
  Preset preset;
};

// Clamps every field to its range.
void clamp_preset(Preset& p);

// JSON <-> model. Parsing is lenient: missing fields keep defaults,
// out-of-range values are clamped, unknown fields are ignored.
bool preset_from_json(const std::string& text, Preset& out, std::string* err);
std::string preset_to_json(const Preset& p);
bool state_from_json(const std::string& text, RuntimeState& out, std::string* err);
std::string state_to_json(const RuntimeState& s);

bool read_text_file(const std::string& path, std::string& out);
bool write_text_file_atomic(const std::string& path, const std::string& text);

Params make_params(const RuntimeState& s);

// Directories. Everything is inside data_dir(); no trailing slashes.
std::string data_dir();          // ~/.local/share/framefx
std::string program_dir();       // .../framefx/app (program, built-in presets; replaced on update)
std::string config_dir();        // .../framefx/user (settings, survives updates)
std::string user_presets_dir();  // .../framefx/user/presets
std::string state_file();        // .../framefx/user/current.json
std::string kill_switch_file();  // .../framefx/user/disable
std::string log_dir();           // .../framefx/logs
// The "Start with the headset" link (panel/autostart.cpp makes it): FrameFX starts with SteamVR.
std::string autostart_link();    // ~/.config/systemd/user/steamvr.service.wants/framefx-autostart.service

bool make_dirs(const std::string& path);

}  // namespace framefx
