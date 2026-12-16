// FrameFX command-line API, for scripts and other programs.
//
//   framefx status                       state, layer and current settings (JSON)
//   framefx enable | disable | toggle    Processing on / off
//   framefx presets                      built-in and saved presets
//   framefx preset <id|name>             load a preset
//   framefx get                          current settings (preset JSON)
//   framefx set <key> <value>            e.g. set sharpen.strength 1.2, set tone.gain 1,1,1.1
//   framefx reset                        back to the Neutral preset
//   framefx update [--install]           check GitHub for a newer build / install it
//   framefx rollback                     go back to the version before the last update
//   framefx autostart on|off             start with the headset (settings stay active while SteamVR runs)
//   framefx service                      what autostart runs (until SteamVR stops)
//   framefx version
//
// Commands change ~/.local/share/framefx/user/current.json; an open FrameFX
// window picks the change up at once. Processing only runs while the window is
// open. Every command prints one JSON object: exit 0 on success, 1 on error
// ({"ok":false,"error":...}), 2 on bad usage.

#include "cli.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <dirent.h>
#include <limits.h>
#include <unistd.h>

#include <nlohmann/json.hpp>

#include "apply.h"
#include "autostart.h"
#include "framefx_shm.h"
#include "preset.h"

namespace fxp = framefx;
using nlohmann::json;

namespace {

struct Options {
  bool pretty = false;
  bool install = false;
};

void print(const json& j, const Options& o) {
  const std::string s = o.pretty ? j.dump(2) : j.dump();
  std::fwrite(s.data(), 1, s.size(), stdout);
  std::fputc('\n', stdout);
  std::fflush(stdout);
}

int fail(const std::string& msg, const Options& o, int code = 1) {
  print({{"ok", false}, {"error", msg}}, o);
  return code;
}

std::string self_dir() {
  char buf[PATH_MAX];
  const ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
  if (n <= 0) return ".";
  buf[n] = 0;
  std::string p(buf);
  return p.substr(0, p.rfind('/'));
}

struct PresetFile {
  std::string id, path;
  bool user = false;
  fxp::Preset preset;
};

std::vector<PresetFile> list_presets() {
  std::vector<PresetFile> out;
  const std::string dirs[2] = {fxp::program_dir() + "/presets", fxp::user_presets_dir()};
  for (int pass = 0; pass < 2; ++pass) {
    std::vector<std::string> names;
    if (DIR* d = opendir(dirs[pass].c_str())) {
      while (dirent* e = readdir(d)) {
        const std::string n = e->d_name;
        if (n.size() > 5 && n.compare(n.size() - 5, 5, ".json") == 0 && n != "schema.json") names.push_back(n);
      }
      closedir(d);
    }
    std::sort(names.begin(), names.end());
    for (const std::string& n : names) {
      PresetFile f;
      f.id = (pass == 1 ? "user/" : "") + n.substr(0, n.size() - 5);
      f.path = dirs[pass] + "/" + n;
      f.user = pass == 1;
      std::string text;
      if (fxp::read_text_file(f.path, text) && fxp::preset_from_json(text, f.preset, nullptr)) out.push_back(f);
    }
  }
  return out;
}

std::string lower(std::string s) {
  for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

const PresetFile* find_preset(const std::vector<PresetFile>& all, const std::string& key) {
  for (const PresetFile& p : all)
    if (p.id == key || p.path == key) return &p;
  for (const PresetFile& p : all)  // by id without "user/", or by display name
    if (lower(p.id.substr(p.user ? 5 : 0)) == lower(key) || lower(p.preset.name) == lower(key)) return &p;
  return nullptr;
}

// Floats rounded to 4 decimals, so 0.15 prints as 0.15 and not 0.15000000596.
void tidy(json& j) {
  if (j.is_number_float())
    j = std::round(j.get<double>() * 1e4) / 1e4;
  else if (j.is_structured())
    for (json& c : j) tidy(c);
}

json preset_obj(const fxp::Preset& p) {
  json j = json::parse(fxp::preset_to_json(p));
  tidy(j);
  return j;
}

bool modified(const fxp::RuntimeState& s) {
  if (s.preset_file.empty()) return false;
  std::string text;
  fxp::Preset p;
  if (!fxp::read_text_file(s.preset_file, text) || !fxp::preset_from_json(text, p, nullptr)) return false;
  return !fxp::same_settings(p, s.preset);
}

json status_json(fxp::Shm* shm, const fxp::RuntimeState& s, bool window_open) {
  json layer = {{"status", "not_started"}};
  fxp::Stats st;
  if (shm && fxp::seq_read(shm->stats, st) && st.status != fxp::kLayerNotSeen) {
    const double age = double(fxp::monotonic_ns() - st.update_ns) / 1e9;
    const char* names[] = {"not_started", "active", "passthrough", "error", "sleeping", "idle"};
    layer["status"] = st.status <= 5 ? names[st.status] : "unknown";
    layer["presenting"] = age <= 1.5;
    layer["gpu_ms"] = std::round(double(st.gpu_ms) * 1000.0) / 1000.0;
    layer["width"] = st.width;
    layer["height"] = st.height;
  }
  std::string id;
  for (const PresetFile& p : list_presets())
    if (p.path == s.preset_file) id = p.id;
  return {{"ok", true},
          {"name", "FrameFX"},
          {"version", kFrameFxVersion},
          {"commit", kFrameFxCommit},
          {"enabled", s.enabled},
          {"lite_edges", s.lite_edges},
          {"lite_when_hot", s.lite_when_hot},
          {"window_open", window_open},
          {"autostart", autostart::enabled("framefx")},
          {"service_running", autostart::lock_held("framefx", "service.lock")},
          {"processing", s.enabled && (window_open || autostart::lock_held("framefx", "service.lock"))},
          {"layer", layer},
          {"preset", {{"id", id}, {"name", s.preset.name}, {"file", s.preset_file}, {"modified", modified(s)}}},
          {"settings", preset_obj(s.preset)}};
}

bool save(const fxp::RuntimeState& s) {
  fxp::make_dirs(fxp::config_dir());
  return fxp::write_text_file_atomic(fxp::state_file(), fxp::state_to_json(s));
}

// "sharpen.strength" / "tone.gain" / "tone.gain.2" inside the preset JSON.
bool set_key(fxp::Preset& p, const std::string& key, const std::string& value, std::string* err) {
  json j = preset_obj(p);
  json* node = &j;
  size_t start = 0;
  while (start <= key.size()) {
    const size_t dot = key.find('.', start);
    const std::string part = key.substr(start, dot == std::string::npos ? std::string::npos : dot - start);
    if (node->is_object() && node->contains(part) && part != "version") {
      node = &(*node)[part];
    } else if (node->is_array() && part.size() == 1 && part[0] >= '0' && part[0] <= '2') {
      node = &(*node)[size_t(part[0] - '0')];
    } else {
      *err = "unknown key: " + key + " (see `framefx get`)";
      return false;
    }
    if (dot == std::string::npos) break;
    start = dot + 1;
  }
  auto number = [&](const std::string& s, double* v) {
    char* end = nullptr;
    *v = std::strtod(s.c_str(), &end);
    return end && end != s.c_str() && *end == 0;
  };
  if (node->is_string()) {
    *node = value;
  } else if (node->is_number()) {
    double v;
    if (!number(value, &v)) return *err = "not a number: " + value, false;
    *node = v;
  } else if (node->is_array()) {  // r,g,b or one value for all three
    std::vector<double> vs;
    size_t b = 0;
    for (;;) {
      const size_t c = value.find(',', b);
      double v;
      if (!number(value.substr(b, c == std::string::npos ? std::string::npos : c - b), &v))
        return *err = "expected 1 or 3 numbers: " + value, false;
      vs.push_back(v);
      if (c == std::string::npos) break;
      b = c + 1;
    }
    if (vs.size() != 1 && vs.size() != 3) return *err = "expected 1 or 3 numbers: " + value, false;
    for (size_t i = 0; i < 3; ++i) (*node)[i] = vs[vs.size() == 1 ? 0 : i];
  } else {
    *err = key + " is a group; set one of its fields";
    return false;
  }
  return fxp::preset_from_json(j.dump(), p, err);  // clamps to the allowed range
}

int usage() {
  std::fputs(
      "FrameFX: post-processing for the whole Steam Frame image.\n"
      "\n"
      "  framefx                        open the window\n"
      "  framefx status                 state, layer and current settings\n"
      "  framefx enable | disable | toggle\n"
      "  framefx presets                list presets\n"
      "  framefx preset <id|name>       load a preset\n"
      "  framefx get                    current settings\n"
      "  framefx set <key> <value>      e.g. set sharpen.strength 1.2 / set tone.gain 1,1,1.1\n"
      "  framefx reset                  back to the Neutral preset\n"
      "  framefx update [--install]     check GitHub for a newer build, or install it\n"
      "  framefx rollback               go back to the version before the last update\n"
      "  framefx autostart on|off       start with the headset: settings stay active while SteamVR runs\n"
      "  framefx lite-edges on|off      no deband/sharpening towards the lens edges (less GPU load)\n"
      "  framefx lite-when-hot on|off   the same, only while the GPU is above 75 C\n"
      "  framefx version\n"
      "\n"
      "Processing runs while the FrameFX window is open. Add --pretty for indented JSON.\n"
      "Exit code 0 on success, 1 on error, 2 on bad usage.\n",
      stderr);
  return 2;
}

// Runs ARGS in a scope of its own (systemd-run --scope), out of the window's: the window runs as a transient
// service, and when the installer closes it, systemd stops everything left in that service, the updater and
// installer too (they died before installing, and the window stayed closed). Plain exec without systemd-run.
// (The same as in FrameHands.)
[[noreturn]] void exec_detached(std::vector<std::string> a) {
  std::vector<std::string> sd = {"systemd-run", "--user", "--scope", "--collect", "--quiet", "--"};
  sd.insert(sd.end(), a.begin(), a.end());
  for (auto* list : {&sd, &a}) {
    std::vector<char*> argv;
    for (std::string& s : *list) argv.push_back(s.data());
    argv.push_back(nullptr);
    execvp(argv[0], argv.data());
  }
  std::fprintf(stderr, "cannot run %s\n", a[0].c_str());
  std::_Exit(127);
}

int update(const Options& o) {
  const std::string dir = self_dir();
  const std::string script = dir + "/update.sh";
  if (access(script.c_str(), R_OK) != 0) return fail("update.sh not found next to framefx-panel", o);
  std::vector<std::string> a = {"bash",     script,         "--repo",  kFrameFxRepo, "--current", kFrameFxVersion,
                                "--asset",  "framefx-aarch64.tar.gz", "--dir", "framefx", "--mode",
                                o.install ? "install" : "check"};
  if (o.install) a.insert(a.end(), {"--stop", "framefx-panel", "--restart", dir + "/framefx-panel"});
  if (o.install) exec_detached(a);
  std::vector<char*> argv;
  for (std::string& s : a) argv.push_back(s.data());
  argv.push_back(nullptr);
  execvp("bash", argv.data());
  return fail("cannot run bash", o);
}

// Goes back to the version kept in app.previous/ (install.sh --rollback, exec
// for the same reason as update) and opens the window again.
int rollback(const Options& o) {
  const std::string script = self_dir() + "/install.sh";
  if (access(script.c_str(), R_OK) != 0) return fail("install.sh not found next to framefx-panel", o);
  exec_detached({"bash", script, "--rollback", "--restart"});
}

}  // namespace

// Anything that is not a window option (--apply, --snapshot) goes to the API,
// so a mistyped command gets an error instead of opening the window.
bool set_autostart(bool on, std::string* err) {
  return autostart::set("framefx", "FrameFX: post-processing while SteamVR runs",
                        self_dir() + "/framefx-panel service", on, err);
}

bool is_cli_command(const char* arg) {
  return std::strcmp(arg, "--apply") != 0 && std::strcmp(arg, "--snapshot") != 0;
}

int run_cli(int argc, char** argv, fxp::Shm* shm, bool window_open) {
  Options o;
  std::vector<std::string> args;
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--pretty") == 0)
      o.pretty = true;
    else if (std::strcmp(argv[i], "--install") == 0)
      o.install = true;
    else
      args.emplace_back(argv[i]);
  }
  const std::string cmd = args.empty() ? "help" : args[0];
  if (cmd == "help" || cmd == "--help" || cmd == "-h") return usage();
  if (cmd == "version" || cmd == "--version") {
    print({{"ok", true}, {"name", "FrameFX"}, {"version", kFrameFxVersion}, {"commit", kFrameFxCommit},
           {"repository", kFrameFxRepo}},
          o);
    return 0;
  }
  if (cmd == "update") return update(o);
  if (cmd == "rollback") return rollback(o);
  if (cmd == "autostart") {
    if (args.size() == 2 && (args[1] == "on" || args[1] == "off")) {
      std::string err;
      if (!set_autostart(args[1] == "on", &err)) return fail(err, o);
    } else if (args.size() != 1) {
      return fail("usage: framefx autostart [on|off]", o, 2);
    }
    print(status_json(shm, fxp::load_state_or_default(), window_open), o);
    return 0;
  }

  fxp::RuntimeState s = fxp::load_state_or_default();
  if (cmd == "status") return print(status_json(shm, s, window_open), o), 0;
  if (cmd == "get") return print(preset_obj(s.preset), o), 0;
  if (cmd == "presets") {
    json list = json::array();
    for (const PresetFile& p : list_presets())
      list.push_back({{"id", p.id},
                      {"name", p.preset.name},
                      {"description", p.preset.description},
                      {"user", p.user},
                      {"current", p.path == s.preset_file}});
    print({{"ok", true}, {"presets", list}}, o);
    return 0;
  }

  if (cmd == "enable" || cmd == "disable" || cmd == "toggle") {
    s.enabled = cmd == "toggle" ? !s.enabled : cmd == "enable";
  } else if (cmd == "preset" || cmd == "reset") {
    if (cmd == "preset" && args.size() != 2) return fail("usage: framefx preset <id|name>", o, 2);
    const std::vector<PresetFile> all = list_presets();
    const PresetFile* p = find_preset(all, cmd == "reset" ? "neutral" : args[1]);
    if (!p) return fail("no such preset: " + (cmd == "reset" ? std::string("neutral") : args[1]) + " (see framefx presets)", o);
    s.preset = p->preset;
    s.preset_file = p->path;
  } else if (cmd == "lite-edges" || cmd == "lite-when-hot") {
    if (args.size() != 2 || (args[1] != "on" && args[1] != "off"))
      return fail("usage: framefx " + cmd + " on|off", o, 2);
    (cmd == "lite-edges" ? s.lite_edges : s.lite_when_hot) = args[1] == "on";
  } else if (cmd == "set") {
    if (args.size() != 3) return fail("usage: framefx set <key> <value>", o, 2);
    std::string err;
    if (!set_key(s.preset, args[1], args[2], &err)) return fail(err, o, 2);
  } else {
    return fail("unknown command: " + cmd + " (see framefx help)", o, 2);
  }
  if (!save(s)) return fail("cannot write " + fxp::state_file(), o);
  print(status_json(shm, s, window_open), o);
  return 0;
}
