// Preset model (mirrors presets/schema.json) plus the runtime state file.
#pragma once

#include <array>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "framefx_shm.h"

namespace framefx {

struct LutRef {
  std::string file;  // relative to the luts directory, *.cube
  float mix = 1.0f;
};

// One custom shader in the chain (see docs/custom-shaders.md).
struct UserShaderState {
  std::string file;  // *.glsl in the shaders directory
  bool enabled = true;
  std::map<std::string, float> params;  // missing -> the shader's default
};

struct Preset {
  std::string name = "Без имени";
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
  std::optional<LutRef> lut;
  std::vector<UserShaderState> shaders;  // run in this order
  bool shaders_specified = false;        // the JSON had a "shaders" key
};

// Everything the overlay persists between runs (~/.local/share/framefx/user/current.json).
struct RuntimeState {
  bool enabled = true;
  bool bypass_right = false;  // A/B comparison
  std::string preset_file;    // file the settings came from, informational
  Preset preset;
};

// Clamps every field to the ranges declared in presets/schema.json.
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
std::string data_dir();          // ~/.local/share/framefx (program files)
std::string config_dir();        // .../framefx/user (settings, survives updates)
std::string user_presets_dir();  // .../framefx/user/presets
std::string luts_dir();          // .../framefx/user/luts
std::string shaders_dir();       // .../framefx/user/shaders
std::string state_file();        // .../framefx/user/current.json
std::string kill_switch_file();  // .../framefx/user/disable
std::string log_dir();           // .../framefx/logs

bool make_dirs(const std::string& path);

}  // namespace framefx
