#include "preset.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>

#include <sys/stat.h>
#include <unistd.h>

#include <nlohmann/json.hpp>

namespace framefx {

using nlohmann::json;

static float clampf(float v, float lo, float hi) { return std::min(hi, std::max(lo, v)); }

void clamp_preset(Preset& p) {
  p.sharpen.strength = clampf(p.sharpen.strength, 0, 1);
  p.sharpen.center_weight = clampf(p.sharpen.center_weight, 0, 1);
  p.sharpen.anti_halo = clampf(p.sharpen.anti_halo, 0, 1);
  p.levels.black = clampf(p.levels.black, 0, 0.2f);
  p.levels.white = clampf(p.levels.white, 0.8f, 1);
  p.levels.gamma = clampf(p.levels.gamma, 0.5f, 2);
  p.color.exposure = clampf(p.color.exposure, -2, 2);
  p.color.contrast = clampf(p.color.contrast, -1, 1);
  p.color.saturation = clampf(p.color.saturation, -1, 1);
  p.color.vibrance = clampf(p.color.vibrance, -1, 1);
  p.color.temperature = clampf(p.color.temperature, -1, 1);
  p.color.tint = clampf(p.color.tint, -1, 1);
  p.color.blue_filter = clampf(p.color.blue_filter, 0, 1);
  for (int i = 0; i < 3; ++i) {
    p.tone.lift[i] = clampf(p.tone.lift[i], -0.25f, 0.25f);
    p.tone.gamma[i] = clampf(p.tone.gamma[i], 0.5f, 2);
    p.tone.gain[i] = clampf(p.tone.gain[i], 0.5f, 2);
  }
  p.deband.strength = clampf(p.deband.strength, 0, 1);
  p.deband.dither = clampf(p.deband.dither, 0, 1);
  if (p.lut) p.lut->mix = clampf(p.lut->mix, 0, 1);
}

template <typename T>
static void jget(const json& j, const char* key, T& v) {
  auto it = j.find(key);
  if (it != j.end() && !it->is_null()) v = it->get<T>();
}

static void get3(const json& j, const char* key, std::array<float, 3>& v) {
  auto it = j.find(key);
  if (it != j.end() && it->is_array() && it->size() == 3)
    for (int i = 0; i < 3; ++i) v[i] = (*it)[i].get<float>();
}

static void from_json_obj(const json& j, Preset& p) {
  jget(j, "name", p.name);
  jget(j, "description", p.description);
  if (auto it = j.find("sharpen"); it != j.end() && it->is_object()) {
    jget(*it, "strength", p.sharpen.strength);
    jget(*it, "center_weight", p.sharpen.center_weight);
    jget(*it, "anti_halo", p.sharpen.anti_halo);
  }
  if (auto it = j.find("levels"); it != j.end() && it->is_object()) {
    jget(*it, "black", p.levels.black);
    jget(*it, "white", p.levels.white);
    jget(*it, "gamma", p.levels.gamma);
  }
  if (auto it = j.find("color"); it != j.end() && it->is_object()) {
    jget(*it, "exposure", p.color.exposure);
    jget(*it, "contrast", p.color.contrast);
    jget(*it, "saturation", p.color.saturation);
    jget(*it, "vibrance", p.color.vibrance);
    jget(*it, "temperature", p.color.temperature);
    jget(*it, "tint", p.color.tint);
    jget(*it, "blue_filter", p.color.blue_filter);
  }
  if (auto it = j.find("tone"); it != j.end() && it->is_object()) {
    get3(*it, "lift", p.tone.lift);
    get3(*it, "gamma", p.tone.gamma);
    get3(*it, "gain", p.tone.gain);
  }
  if (auto it = j.find("deband"); it != j.end() && it->is_object()) {
    jget(*it, "strength", p.deband.strength);
    jget(*it, "dither", p.deband.dither);
  }
  if (auto it = j.find("lut"); it != j.end() && it->is_object()) {
    LutRef r;
    jget(*it, "file", r.file);
    jget(*it, "mix", r.mix);
    if (!r.file.empty()) p.lut = r;
  }
  if (auto it = j.find("shaders"); it != j.end() && it->is_array()) {
    p.shaders_specified = true;
    for (const json& e : *it) {
      if (!e.is_object()) continue;
      UserShaderState s;
      jget(e, "file", s.file);
      jget(e, "enabled", s.enabled);
      if (auto pit = e.find("params"); pit != e.end() && pit->is_object())
        for (auto kv = pit->begin(); kv != pit->end(); ++kv)
          if (kv.value().is_number()) s.params[kv.key()] = kv.value().get<float>();
      if (!s.file.empty() && s.file.find('/') == std::string::npos) p.shaders.push_back(std::move(s));
    }
  }
  clamp_preset(p);
}

static json to_json_obj(const Preset& p) {
  json j;
  j["version"] = 1;
  j["name"] = p.name;
  if (!p.description.empty()) j["description"] = p.description;
  j["sharpen"] = {{"strength", p.sharpen.strength},
                  {"center_weight", p.sharpen.center_weight},
                  {"anti_halo", p.sharpen.anti_halo}};
  j["levels"] = {{"black", p.levels.black}, {"white", p.levels.white}, {"gamma", p.levels.gamma}};
  j["color"] = {{"exposure", p.color.exposure},       {"contrast", p.color.contrast},
                {"saturation", p.color.saturation},   {"vibrance", p.color.vibrance},
                {"temperature", p.color.temperature}, {"tint", p.color.tint},
                {"blue_filter", p.color.blue_filter}};
  j["tone"] = {{"lift", p.tone.lift}, {"gamma", p.tone.gamma}, {"gain", p.tone.gain}};
  j["deband"] = {{"strength", p.deband.strength}, {"dither", p.deband.dither}};
  if (p.lut)
    j["lut"] = {{"file", p.lut->file}, {"mix", p.lut->mix}};
  else
    j["lut"] = nullptr;
  if (!p.shaders.empty()) {
    json arr = json::array();
    for (const UserShaderState& s : p.shaders) {
      json params = json::object();
      for (const auto& kv : s.params) params[kv.first] = kv.second;
      arr.push_back({{"file", s.file}, {"enabled", s.enabled}, {"params", params}});
    }
    j["shaders"] = arr;
  }
  return j;
}

bool preset_from_json(const std::string& text, Preset& out, std::string* err) {
  try {
    json j = json::parse(text);
    if (!j.is_object()) {
      if (err) *err = "preset is not a JSON object";
      return false;
    }
    Preset p;
    from_json_obj(j, p);
    out = std::move(p);
    return true;
  } catch (const std::exception& e) {
    if (err) *err = e.what();
    return false;
  }
}

std::string preset_to_json(const Preset& p) { return to_json_obj(p).dump(2) + "\n"; }

bool state_from_json(const std::string& text, RuntimeState& out, std::string* err) {
  try {
    json j = json::parse(text);
    RuntimeState s;
    jget(j, "enabled", s.enabled);
    jget(j, "ab_bypass_right", s.bypass_right);
    jget(j, "preset_file", s.preset_file);
    if (auto it = j.find("preset"); it != j.end() && it->is_object()) from_json_obj(*it, s.preset);
    out = std::move(s);
    return true;
  } catch (const std::exception& e) {
    if (err) *err = e.what();
    return false;
  }
}

std::string state_to_json(const RuntimeState& s) {
  json j;
  j["enabled"] = s.enabled;
  j["ab_bypass_right"] = s.bypass_right;
  j["preset_file"] = s.preset_file;
  j["preset"] = to_json_obj(s.preset);
  return j.dump(2) + "\n";
}

bool read_text_file(const std::string& path, std::string& out) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return false;
  std::ostringstream ss;
  ss << f.rdbuf();
  out = ss.str();
  return true;
}

bool write_text_file_atomic(const std::string& path, const std::string& text) {
  const std::string tmp = path + ".tmp";
  {
    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    f << text;
    if (!f.flush()) return false;
  }
  return std::rename(tmp.c_str(), path.c_str()) == 0;
}

Params make_params(const RuntimeState& s) {
  Params p;
  p.flags = (s.enabled ? kFlagEnabled : 0u) | (s.bypass_right ? kFlagBypassRight : 0u);
  p.sharpen_strength = s.preset.sharpen.strength;
  p.sharpen_center_weight = s.preset.sharpen.center_weight;
  p.sharpen_anti_halo = s.preset.sharpen.anti_halo;
  p.deband_strength = s.preset.deband.strength;
  p.dither = s.preset.deband.dither;
  return p;
}

static std::string home() {
  const char* h = std::getenv("HOME");
  return (h && *h) ? h : "/tmp";
}

static std::string xdg(const char* var, const char* fallback_rel) {
  const char* v = std::getenv(var);
  if (v && *v == '/') return v;
  return home() + "/" + fallback_rel;
}

// Everything FrameFX owns lives under one folder (data_dir), so uninstalling
// is a single rm -rf plus the layer manifest and the SteamVR registration.
std::string config_dir() { return data_dir() + "/user"; }
std::string user_presets_dir() { return config_dir() + "/presets"; }
std::string luts_dir() { return config_dir() + "/luts"; }
std::string shaders_dir() { return config_dir() + "/shaders"; }
std::string state_file() { return config_dir() + "/current.json"; }
std::string kill_switch_file() { return config_dir() + "/disable"; }
std::string log_dir() { return data_dir() + "/logs"; }
std::string data_dir() { return xdg("XDG_DATA_HOME", ".local/share") + "/framefx"; }

bool make_dirs(const std::string& path) {
  if (path.empty()) return false;
  std::string cur;
  size_t pos = 0;
  while (pos != std::string::npos) {
    pos = path.find('/', pos + 1);
    cur = path.substr(0, pos);
    if (cur.empty()) continue;
    if (mkdir(cur.c_str(), 0755) != 0 && errno != EEXIST) return false;
  }
  return true;
}

}  // namespace framefx
