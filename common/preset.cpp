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
#include <fcntl.h>

namespace framefx {

using nlohmann::json;

static float clampr(float v, const Range& r) { return std::min(r.hi, std::max(r.lo, v)); }

void clamp_preset(Preset& p) {
  using namespace ranges;
  p.sharpen.strength = clampr(p.sharpen.strength, kSharpen);
  p.sharpen.center_weight = clampr(p.sharpen.center_weight, kCenterWeight);
  p.sharpen.anti_halo = clampr(p.sharpen.anti_halo, kAntiHalo);
  p.levels.black = clampr(p.levels.black, kBlack);
  p.levels.white = clampr(p.levels.white, kWhite);
  p.levels.gamma = clampr(p.levels.gamma, kGamma);
  p.color.exposure = clampr(p.color.exposure, kExposure);
  p.color.contrast = clampr(p.color.contrast, kContrast);
  p.color.saturation = clampr(p.color.saturation, kSaturation);
  p.color.vibrance = clampr(p.color.vibrance, kVibrance);
  p.color.temperature = clampr(p.color.temperature, kTemperature);
  p.color.tint = clampr(p.color.tint, kTint);
  p.color.blue_filter = clampr(p.color.blue_filter, kBlueFilter);
  for (int i = 0; i < 3; ++i) {
    p.tone.lift[i] = clampr(p.tone.lift[i], kLift);
    p.tone.gamma[i] = clampr(p.tone.gamma[i], kToneGamma);
    p.tone.gain[i] = clampr(p.tone.gain[i], kGain);
  }
  p.deband.strength = clampr(p.deband.strength, kDeband);
  p.deband.dither = clampr(p.deband.dither, kDither);
}

bool same_settings(const Preset& a, const Preset& b) {
  return a.sharpen.strength == b.sharpen.strength && a.sharpen.center_weight == b.sharpen.center_weight &&
         a.sharpen.anti_halo == b.sharpen.anti_halo && a.levels.black == b.levels.black &&
         a.levels.white == b.levels.white && a.levels.gamma == b.levels.gamma &&
         a.color.exposure == b.color.exposure && a.color.contrast == b.color.contrast &&
         a.color.saturation == b.color.saturation && a.color.vibrance == b.color.vibrance &&
         a.color.temperature == b.color.temperature && a.color.tint == b.color.tint &&
         a.color.blue_filter == b.color.blue_filter && a.tone.lift == b.tone.lift && a.tone.gamma == b.tone.gamma &&
         a.tone.gain == b.tone.gain && a.deband.strength == b.deband.strength && a.deband.dither == b.deband.dither;
}
bool colour_is_neutral(const Preset& p) {
  const Preset n;
  return p.levels.black == n.levels.black && p.levels.white == n.levels.white && p.levels.gamma == n.levels.gamma &&
         p.color.exposure == n.color.exposure && p.color.contrast == n.color.contrast &&
         p.color.saturation == n.color.saturation && p.color.vibrance == n.color.vibrance &&
         p.color.temperature == n.color.temperature && p.color.tint == n.color.tint &&
         p.color.blue_filter == n.color.blue_filter && p.tone.lift == n.tone.lift && p.tone.gamma == n.tone.gamma &&
         p.tone.gain == n.tone.gain;
}

bool changes_nothing(const Preset& p) {
  return colour_is_neutral(p) && p.sharpen.strength <= 0 && p.deband.strength <= 0 && p.deband.dither <= 0;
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
    jget(j, "lite_edges", s.lite_edges);
    jget(j, "lite_when_hot", s.lite_when_hot);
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
  j["lite_edges"] = s.lite_edges;
  j["lite_when_hot"] = s.lite_when_hot;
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
  struct stat st;
  const bool existed = stat(path.c_str(), &st) == 0;
  const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
  if (fd < 0) return false;
  if (existed) fchmod(fd, st.st_mode & 0777);  // keep the file's permissions
  bool ok = true;
  for (size_t done = 0; ok && done < text.size();) {
    const ssize_t n = ::write(fd, text.data() + done, text.size() - done);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) ok = false;
    else done += size_t(n);
  }
  // On the disk before the rename: if the battery dies right then, the old file or the
  // new one is there afterwards, never an empty one.
  ok = ok && ::fsync(fd) == 0;
  ok = ::close(fd) == 0 && ok;
  if (ok && std::rename(tmp.c_str(), path.c_str()) == 0) return true;
  std::remove(tmp.c_str());
  return false;
}

Params make_params(const RuntimeState& s) {
  Params p;
  p.flags = (s.enabled ? kFlagEnabled : 0u) | (s.bypass_right ? kFlagBypassRight : 0u) |
            (colour_is_neutral(s.preset) ? kFlagLutIdentity : 0u) | (s.lite_edges ? kFlagLiteEdges : 0u) |
            (s.lite_when_hot ? kFlagLiteWhenHot : 0u);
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
// is a single rm -rf plus the layer manifest. Same layout as FrameAwake:
// app/ (program), app.previous/ (rollback), user/ (settings), logs/.
std::string config_dir() { return data_dir() + "/user"; }
std::string user_presets_dir() { return config_dir() + "/presets"; }
std::string state_file() { return config_dir() + "/current.json"; }
std::string kill_switch_file() { return config_dir() + "/disable"; }
std::string log_dir() { return data_dir() + "/logs"; }
std::string autostart_link() {
  const char* x = std::getenv("XDG_CONFIG_HOME");
  return ((x && *x) ? std::string(x) : home() + "/.config") +
         "/systemd/user/steamvr.service.wants/framefx-autostart.service";
}
std::string data_dir() { return xdg("XDG_DATA_HOME", ".local/share") + "/framefx"; }
std::string program_dir() { return data_dir() + "/app"; }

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
