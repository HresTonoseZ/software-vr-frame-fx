#include "panel.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <fstream>

#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include <nlohmann/json.hpp>

#include "autostart.h"
#include "cli.h"

namespace fxp = framefx;
namespace rng = framefx::ranges;

namespace {

// Steam Frame palette: near-black surfaces, Steam blue accent.
const ImU32 kBg = IM_COL32(11, 12, 15, 255);
const ImU32 kSide = IM_COL32(5, 6, 8, 255);
const ImU32 kCard = IM_COL32(23, 25, 30, 255);
const ImU32 kCardHover = IM_COL32(33, 36, 43, 255);
const ImU32 kButton = IM_COL32(40, 44, 52, 255);
const ImU32 kButtonHover = IM_COL32(54, 59, 70, 255);
const ImU32 kTrack = IM_COL32(44, 48, 56, 255);
const ImU32 kAccent = IM_COL32(26, 159, 255, 255);
const ImU32 kAccentHover = IM_COL32(64, 176, 255, 255);
const ImU32 kAccentSoft = IM_COL32(26, 159, 255, 45);
const ImU32 kDanger = IM_COL32(200, 60, 55, 255);
const ImU32 kDangerHover = IM_COL32(220, 80, 75, 255);
const ImU32 kText = IM_COL32(222, 224, 226, 255);
const ImU32 kDim = IM_COL32(128, 135, 145, 255);
const ImU32 kLine = IM_COL32(255, 255, 255, 12);
const ImU32 kGreen = IM_COL32(89, 191, 64, 255);
const ImU32 kWarn = IM_COL32(229, 161, 75, 255);
const ImU32 kRed = IM_COL32(232, 88, 88, 255);
const ImU32 kGreenCh = IM_COL32(96, 200, 96, 255);
const ImU32 kBlueCh = IM_COL32(80, 140, 255, 255);
const ImU32 kMagenta = IM_COL32(200, 110, 220, 255);

// Width of the slider column; shrinks with narrow windows.
float control_width(float row_width) { return std::min(600.0f, row_width * 0.55f); }

const char* const kPages[] = {"Home", "Sharpness and detail", "Colour", "Levels and tones", "Developers", "About"};

std::string short_sha(const std::string& s) { return s.size() > 7 ? s.substr(0, 7) : s; }

// Floats rounded to 4 decimals for display (as the API prints them).
void tidy(nlohmann::json& j) {
  if (j.is_number_float())
    j = std::round(j.get<double>() * 1e4) / 1e4;
  else if (j.is_structured())
    for (nlohmann::json& c : j) tidy(c);
}

ImVec2 text_size(ImFont* f, const char* s, float wrap = 0.0f) { return f->CalcTextSizeA(f->FontSize, FLT_MAX, wrap, s); }

void draw_text(ImDrawList* dl, ImFont* f, ImVec2 p, ImU32 c, const char* s, float wrap = 0.0f) {
  dl->AddText(f, f->FontSize, p, c, s, nullptr, wrap);
}

// Ends a custom widget: moves the cursor below it and validates the extent.
void advance_to(float x, float y) {
  ImGui::SetCursorScreenPos(ImVec2(x, y));
  ImGui::Dummy(ImVec2(1.0f, 0.0f));
}

// Word-wraps `s` to `wrap` pixels, keeping at most `max_lines` whole lines and
// ending with "..." when something was cut.
std::string fit_lines(ImFont* f, const std::string& s, float wrap, int max_lines) {
  const char* const b = s.c_str();
  const char* const e = b + s.size();
  const char* cur = b;
  for (int line = 0; line < max_lines && cur < e; ++line) {
    const bool last = line == max_lines - 1;
    const char* br = f->CalcWordWrapPositionA(1.0f, cur, e, last ? wrap - 40.0f : wrap);
    if (br <= cur) br = cur + 1;
    if (last && br < e) {
      std::string out(b, br);
      while (!out.empty() && std::strchr(" ,.:", out.back())) out.pop_back();
      return out + "...";
    }
    cur = br;
    while (cur < e && (*cur == ' ' || *cur == '\n')) ++cur;
  }
  return s;
}

// Height of a settings row with an optional wrapped description.
float row_height(ImFont* regular, ImFont* small, const char* desc, float wrap) {
  if (!desc || !*desc) return 80.0f;
  const float dh = small->CalcTextSizeA(small->FontSize, FLT_MAX, wrap, desc).y;
  return std::max(100.0f, 16.0f + regular->FontSize + 6.0f + dh + 20.0f);
}

std::vector<std::string> list_json(const std::string& dir) {
  std::vector<std::string> out;
  if (DIR* d = opendir(dir.c_str())) {
    while (dirent* e = readdir(d)) {
      const std::string n = e->d_name;
      if (n.size() > 5 && n.compare(n.size() - 5, 5, ".json") == 0 && n != "schema.json") out.push_back(n);
    }
    closedir(d);
  }
  std::sort(out.begin(), out.end());
  return out;
}

std::string trim(const std::string& s) {
  const size_t a = s.find_first_not_of(" \t\r\n");
  if (a == std::string::npos) return "";
  return s.substr(a, s.find_last_not_of(" \t\r\n") - a + 1);
}

}  // namespace

int Panel::page_count() { return int(sizeof(kPages) / sizeof(kPages[0])); }

Panel::Panel(fxp::Shm* shm, const UiFonts& fonts, std::string exe_dir)
    : shm_(shm), fonts_(fonts), exe_dir_(std::move(exe_dir)) {
  state_mtime_ = state_mtime();
  state_ = fxp::load_state_or_default();
  loaded_ = state_.preset;
  std::string text;
  fxp::Preset p;
  if (!state_.preset_file.empty() && fxp::read_text_file(state_.preset_file, text) &&
      fxp::preset_from_json(text, p, nullptr))
    loaded_ = p;
  else
    state_.preset_file.clear();  // the file is gone: nothing to compare against
  reload_presets();
  autostart_ = autostart::enabled("framefx");
  // The page that was open last time.
  std::ifstream f(fxp::config_dir() + "/ui.json");
  const nlohmann::json j = nlohmann::json::parse(f, nullptr, false);
  if (j.is_object() && j.contains("page") && j["page"].is_number_integer())
    page_ = std::clamp(j["page"].get<int>(), 0, page_count() - 1);
  saved_page_ = page_;
}

void Panel::save_ui() {
  if (page_ == saved_page_) return;
  saved_page_ = page_;
  fxp::make_dirs(fxp::config_dir());
  std::ofstream(fxp::config_dir() + "/ui.json") << nlohmann::json{{"page", page_}}.dump() << std::endl;
}

void Panel::save_now() {
  if (!save_pending_) return;
  fxp::make_dirs(fxp::config_dir());
  if (fxp::write_text_file_atomic(fxp::state_file(), fxp::state_to_json(state_))) save_pending_ = false;
}

Panel::~Panel() {
  if (upd_thread_.joinable()) upd_thread_.join();
  if (autostart_thread_.joinable()) autostart_thread_.join();
}

// The switch moves at once; systemctl runs in the background (about a second),
// so the window never freezes and a second tap cannot undo the first.
void Panel::set_autostart_async(bool on) {
  if (now_s_ < autostart_tap_until_s_) return;
  {
    std::lock_guard<std::mutex> l(upd_mu_);
    if (autostart_busy_) return;
    autostart_busy_ = true;
  }
  autostart_tap_until_s_ = now_s_ + 1.0;
  autostart_ = on;
  toast(on ? "Opens with the headset, with your settings" : "Opens only when you start it");
  if (autostart_thread_.joinable()) autostart_thread_.join();
  autostart_thread_ = std::thread([this, on] {
    std::string err;
    const bool ok = set_autostart(on, &err);
    std::lock_guard<std::mutex> l(upd_mu_);
    if (!ok) autostart_error_ = err.empty() ? "could not change Start with the headset" : err;
    autostart_busy_ = false;
    upd_changed_ = true;
  });
}

// ------------------------------------------------------------ api, update --

long long Panel::state_mtime() const {
  struct stat st;
  if (stat(fxp::state_file().c_str(), &st) != 0) return 0;
  return (long long)st.st_mtim.tv_sec * 1000000000LL + st.st_mtim.tv_nsec;
}

void Panel::reload_state_if_changed() {
  const long long m = state_mtime();
  if (m == state_mtime_ || m == 0) return;
  state_mtime_ = m;
  fxp::RuntimeState s;
  std::string text;
  if (!fxp::read_text_file(fxp::state_file(), text) || !fxp::state_from_json(text, s, nullptr)) return;
  state_ = s;
  loaded_ = s.preset;
  fxp::Preset p;
  if (!s.preset_file.empty() && fxp::read_text_file(s.preset_file, text) && fxp::preset_from_json(text, p, nullptr))
    loaded_ = p;
  save_pending_ = false;  // the file already holds it
  colour_dirty_ = params_dirty_ = true;
  reload_presets();
}

void Panel::check_update() {
  {
    std::lock_guard<std::mutex> l(upd_mu_);
    if (upd_.state == UpdateInfo::State::Checking) return;
    upd_.state = UpdateInfo::State::Checking;
  }
  if (upd_thread_.joinable()) upd_thread_.join();
  upd_thread_ = std::thread([this] {
    std::string out;
    const std::string cmd = "'" + exe_dir_ + "/framefx-panel' update 2>/dev/null";
    if (FILE* p = popen(cmd.c_str(), "r")) {
      char buf[1024];
      size_t n;
      while ((n = std::fread(buf, 1, sizeof(buf), p)) > 0) out.append(buf, n);
      pclose(p);
    }
    const nlohmann::json j = nlohmann::json::parse(out, nullptr, false);
    std::lock_guard<std::mutex> l(upd_mu_);
    upd_.state = UpdateInfo::State::Done;
    upd_.ok = j.is_object() && j.value("ok", false);
    upd_.available = j.is_object() && j.value("available", false);
    upd_.latest = j.is_object() ? j.value("latest", std::string()) : "";
    upd_.error = j.is_object() ? j.value("error", std::string()) : "No answer from the updater";
    upd_changed_ = true;
  });
}

// The updater closes this window, installs and opens it again.
void Panel::start_update() {
  std::remove(update_progress_file().c_str());
  const std::string cmd = "setsid '" + exe_dir_ + "/framefx-panel' update --install >/dev/null 2>&1 < /dev/null &";
  updating_ = std::system(cmd.c_str()) == 0;
  toast(updating_ ? "Updating... FrameFX will reopen" : "Could not start the update", 10.0);
}

// The updater's progress (update.sh writes it): "downloading PERCENT", "installing", "done", "failed MESSAGE".
std::string Panel::update_progress_file() const { return autostart::runtime_dir("framefx") + "/update.progress"; }

void Panel::draw_update_progress() {
  const std::string& p = update_progress_;
  float frac = 0.0f;
  std::string label = "Starting the update...";
  if (p.rfind("downloading ", 0) == 0) {
    const int pc = std::clamp(std::atoi(p.c_str() + 12), 0, 100);
    frac = pc / 100.0f;
    label = "Downloading the update... " + std::to_string(pc) + "%";
  } else if (p == "installing" || p == "done") {
    frac = 1.0f;
    label = "Installing... this window closes and opens again by itself";
  }
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 a = ImGui::GetCursorScreenPos();
  const float w = std::min(ImGui::GetContentRegionAvail().x, 720.0f), bh = 14.0f;
  dl->AddRectFilled(a, ImVec2(a.x + w, a.y + bh), kTrack, bh * 0.5f);
  if (frac > 0.0f) dl->AddRectFilled(a, ImVec2(a.x + std::max(bh, w * frac), a.y + bh), kAccent, bh * 0.5f);
  advance_to(a.x, a.y + bh + 18);
  note(label.c_str(), 0);
}

// ---------------------------------------------------------------- presets --

void Panel::reload_presets() {
  presets_.clear();
  const std::string dirs[2] = {fxp::program_dir() + "/presets", fxp::user_presets_dir()};
  for (int pass = 0; pass < 2; ++pass) {
    std::vector<std::string> files = list_json(dirs[pass]);
    if (pass == 0) {
      // Neutral first among the built-ins, Elden Ring first among the games.
      const auto rank = [](const std::string& f) {
        if (f == "neutral.json") return 0;
        if (f == "game-elden-ring.json") return 1;
        if (f.compare(0, 15, "game-elden-ring") == 0) return 2;
        return 3;
      };
      std::stable_sort(files.begin(), files.end(),
                       [&](const std::string& a, const std::string& b) { return rank(a) < rank(b); });
    }
    for (const std::string& f : files) {
      std::string text;
      PresetEntry e;
      e.path = dirs[pass] + "/" + f;
      e.user = pass == 1;
      e.game = pass == 0 && f.compare(0, 5, "game-") == 0;
      if (fxp::read_text_file(e.path, text) && fxp::preset_from_json(text, e.preset, nullptr))
        presets_.push_back(std::move(e));
    }
  }
}

void Panel::load_preset(const PresetEntry& e) {
  state_.preset = e.preset;
  state_.preset_file = e.path;
  loaded_ = e.preset;
  confirm_delete_until_s_ = 0;
  colour_dirty_ = params_dirty_ = save_pending_ = true;
  last_change_s_ = now_s_;
}

bool Panel::current_is_user() const {
  const std::string dir = fxp::user_presets_dir() + "/";
  return state_.preset_file.compare(0, dir.size(), dir) == 0;
}

bool Panel::modified() const { return !state_.preset_file.empty() && !fxp::same_settings(state_.preset, loaded_); }

void Panel::ask_name(Naming what, const std::string& initial) {
  naming_ = what;
  naming_open_ = true;
  std::snprintf(name_buf_, sizeof(name_buf_), "%s", initial.c_str());
}

// Modal "name your preset" box with a text field. On the Steam Frame the
// window bar's keyboard button types into it.
void Panel::naming_dialog() {
  if (naming_ == Naming::Idle) return;
  if (naming_open_) {
    ImGui::OpenPopup("##naming");
    naming_open_ = false;
  }
  ImGuiIO& io = ImGui::GetIO();
  ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.4f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
  ImGui::SetNextWindowSize(ImVec2(std::min(760.0f, io.DisplaySize.x - 80.0f), 0.0f));
  ImGui::PushStyleColor(ImGuiCol_PopupBg, ImGui::ColorConvertU32ToFloat4(kCard));
  ImGui::PushStyleColor(ImGuiCol_ModalWindowDimBg, ImVec4(0, 0, 0, 0.65f));
  ImGui::PushStyleColor(ImGuiCol_FrameBg, ImGui::ColorConvertU32ToFloat4(kTrack));
  ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(kText));
  ImGui::PushStyleColor(ImGuiCol_Border, ImGui::ColorConvertU32ToFloat4(kLine));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(36, 32));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 12.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(18, 14));
  ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 8.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(16, 20));
  if (ImGui::BeginPopupModal("##naming", nullptr,
                             ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                                 ImGuiWindowFlags_NoSavedSettings)) {
    ImGui::PushFont(fonts_.bold);
    ImGui::TextUnformatted(naming_ == Naming::Rename ? "Rename preset" : "Name your preset");
    ImGui::PopFont();
    ImGui::PushFont(fonts_.small);
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(kDim), "Use the keyboard button on the window bar to type.");
    ImGui::PopFont();
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    ImGui::SetNextItemWidth(-FLT_MIN);
    const bool enter = ImGui::InputText("##name", name_buf_, sizeof(name_buf_),
                                        ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
    const bool ok = button("Save", true, 200) || enter;
    ImGui::SameLine(0, 16);
    const bool cancel = button("Cancel", false, 200) || ImGui::IsKeyPressed(ImGuiKey_Escape);
    if (ok || cancel) {
      const Naming what = naming_;
      naming_ = Naming::Idle;
      ImGui::CloseCurrentPopup();
      const std::string name = trim(name_buf_);
      if (ok && what == Naming::SaveNew) save_new(name);
      if (ok && what == Naming::Rename && !name.empty()) rename_current(name);
    }
    ImGui::EndPopup();
  } else {
    naming_ = Naming::Idle;  // closed some other way
  }
  ImGui::PopStyleVar(5);
  ImGui::PopStyleColor(5);
}

void Panel::save_new(const std::string& name) {
  const std::string dir = fxp::user_presets_dir();
  if (!fxp::make_dirs(dir)) return toast("Could not create the presets folder");
  int n = 1;
  std::string path;
  do path = dir + "/custom-" + std::to_string(n) + ".json";
  while (access(path.c_str(), F_OK) == 0 && ++n < 10000);
  fxp::Preset p = state_.preset;
  p.name = name.empty() ? "Custom " + std::to_string(n) : name;
  p.description = "My preset";
  if (!fxp::write_text_file_atomic(path, fxp::preset_to_json(p))) return toast("Could not save the preset");
  state_.preset = p;
  state_.preset_file = path;
  loaded_ = p;
  save_pending_ = true;
  reload_presets();
  toast("Saved: " + p.name);
}

void Panel::save_changes() {
  if (!current_is_user()) return;
  fxp::Preset p = state_.preset;
  p.name = loaded_.name;
  p.description = loaded_.description;
  if (!fxp::write_text_file_atomic(state_.preset_file, fxp::preset_to_json(p))) return toast("Could not save the preset");
  state_.preset = p;
  loaded_ = p;
  save_pending_ = true;
  reload_presets();
  toast("Saved changes to " + p.name);
}

void Panel::rename_current(const std::string& name) {
  if (!current_is_user()) return;
  fxp::Preset p = loaded_;  // only the name changes, unsaved slider edits stay unsaved
  p.name = name;
  if (!fxp::write_text_file_atomic(state_.preset_file, fxp::preset_to_json(p))) return toast("Could not rename the preset");
  loaded_.name = name;
  state_.preset.name = name;
  save_pending_ = true;
  reload_presets();
  toast("Renamed to " + name);
}

void Panel::delete_current() {
  if (!current_is_user()) return;
  const std::string name = loaded_.name;
  if (std::remove(state_.preset_file.c_str()) != 0) return toast("Could not delete the preset");
  state_.preset_file.clear();  // the settings stay on screen, just not tied to a preset
  loaded_ = state_.preset;
  confirm_delete_until_s_ = 0;
  save_pending_ = true;
  reload_presets();
  toast("Deleted " + name);
}

void Panel::mark_colour() {
  colour_dirty_ = save_pending_ = true;
  last_change_s_ = now_s_;
}

void Panel::mark_params() {
  params_dirty_ = save_pending_ = true;
  last_change_s_ = now_s_;
}

void Panel::toast(const std::string& text, double seconds) {
  toast_ = text;
  toast_until_s_ = now_s_ + seconds;
}

std::string Panel::status_line(bool* ok) const {
  *ok = false;
  if (preview_) return *ok = true, std::string("Running");
  fxp::Stats st;
  if (!shm_ || !fxp::seq_read(shm_->stats, st) || st.status == fxp::kLayerNotSeen)
    return "Layer not started yet. Restart SteamVR.";
  if (st.status == fxp::kLayerPassthrough) return "Layer off (kill switch or crash guard)";
  if (st.status == fxp::kLayerError) return "Layer error, see logs/layer.log";
  if (st.status == fxp::kLayerSleeping && double(fxp::monotonic_ns() - st.update_ns) / 1e9 <= 1.5) {
    *ok = !state_.enabled;
    return state_.enabled ? "Starting..." : "Off · no GPU load";
  }
  if (st.status == fxp::kLayerIdle && double(fxp::monotonic_ns() - st.update_ns) / 1e9 <= 1.5)
    return *ok = true, std::string("Running · these settings change nothing, no pass");
  if (double(fxp::monotonic_ns() - st.update_ns) / 1e9 > 1.5) return "The compositor is not presenting frames";
  *ok = true;
  // One decimal: the line (and so the window) only redraws when the load really changes.
  char buf[160];
  std::snprintf(buf, sizeof(buf), "Running · %.1f ms GPU%s", st.gpu_ms,
                st.pass_mode == fxp::kPassSeparate ? " · fallback mode" : "");
  return buf;
}

// --------------------------------------------------------------- widgets --

void Panel::toggle_switch(ImVec2 right_centre, bool on) {
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const float w = 76, h = 40;
  const ImVec2 a(right_centre.x - w, right_centre.y - h * 0.5f);
  dl->AddRectFilled(a, ImVec2(a.x + w, a.y + h), on ? kAccent : kTrack, h * 0.5f);
  const float kx = on ? a.x + w - h * 0.5f : a.x + h * 0.5f;
  dl->AddCircleFilled(ImVec2(kx, right_centre.y), h * 0.5f - 5, on ? IM_COL32_WHITE : kText, 32);
}

bool Panel::slider_row(const char* label, const char* desc, float* v, const fxp::Range& r, const char* fmt,
                       ImU32 fill) {
  ImGui::PushID(label);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const float w = ImGui::GetContentRegionAvail().x;
  const float x1 = p.x + w;
  const float control_w = control_width(w);
  const float label_w = w - control_w - 32;
  const float h = row_height(fonts_.regular, fonts_.small, desc, label_w);

  const float ly = p.y + (desc ? 16.0f : (h - fonts_.regular->FontSize) * 0.5f);
  draw_text(dl, fonts_.regular, ImVec2(p.x, ly), kText, label);
  if (desc) draw_text(dl, fonts_.small, ImVec2(p.x, ly + fonts_.regular->FontSize + 6), kDim, desc, label_w);

  const float val_w = 120.0f;
  const float tx0 = x1 - control_w, tx1 = x1 - val_w - 20, ty = p.y + h * 0.5f, span = tx1 - tx0;
  ImGui::SetCursorScreenPos(ImVec2(tx0 - 20, p.y));
  interact(ImGui::InvisibleButton("##slider", ImVec2(span + 40, h)));
  bool changed = false;
  if (ImGui::IsItemActive()) {
    const float t = std::clamp((ImGui::GetIO().MousePos.x - tx0) / span, 0.0f, 1.0f);
    const float nv = r.lo + t * (r.hi - r.lo);
    if (nv != *v) {
      *v = nv;
      changed = true;
    }
    // Like Steam's sliders: a tick every 1/40 of the range, a bump at either end.
    const int bucket = int(t * 40.0f);
    if (step_slider_ != ImGui::GetItemID()) {
      step_slider_ = ImGui::GetItemID();
      step_bucket_ = bucket;
    } else if (bucket != step_bucket_) {
      const bool edge = (t <= 0.0f || t >= 1.0f);
      step_bucket_ = bucket;
      feedback(edge ? Feedback::Edge : Feedback::Step);
    }
  }
  const bool hot = ImGui::IsItemHovered() || ImGui::IsItemActive();

  const float t = std::clamp((*v - r.lo) / (r.hi - r.lo), 0.0f, 1.0f);
  const float z = std::clamp((r.neutral - r.lo) / (r.hi - r.lo), 0.0f, 1.0f);
  dl->AddRectFilled(ImVec2(tx0, ty - 4), ImVec2(tx1, ty + 4), kTrack, 4);
  const float a = tx0 + span * std::min(z, t), b = tx0 + span * std::max(z, t);
  if (b > a) dl->AddRectFilled(ImVec2(a, ty - 4), ImVec2(b, ty + 4), fill, 4);
  if (z > 0.0f && z < 1.0f)
    dl->AddRectFilled(ImVec2(tx0 + span * z - 1, ty - 11), ImVec2(tx0 + span * z + 1, ty + 11), kDim);
  const float kx = tx0 + span * t;
  if (hot) dl->AddCircleFilled(ImVec2(kx, ty), 26, kAccentSoft, 32);
  dl->AddCircleFilled(ImVec2(kx, ty), 15, IM_COL32_WHITE, 32);

  char buf[48];
  std::snprintf(buf, sizeof(buf), fmt, *v);
  const ImVec2 ts = text_size(fonts_.regular, buf);
  draw_text(dl, fonts_.regular, ImVec2(x1 - ts.x, ty - ts.y * 0.5f), hot ? IM_COL32_WHITE : kText, buf);

  dl->AddLine(ImVec2(p.x, p.y + h - 0.5f), ImVec2(x1, p.y + h - 0.5f), kLine, 1.0f);
  advance_to(p.x, p.y + h);
  ImGui::PopID();
  return changed;
}

bool Panel::nav_item(const char* label, bool selected, float width) {
  ImGui::PushID(label);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const float h = 68.0f;
  const bool clicked = interact(ImGui::InvisibleButton("##nav", ImVec2(width, h)));
  if (selected || ImGui::IsItemHovered())
    dl->AddRectFilled(p, ImVec2(p.x + width, p.y + h), selected ? kCard : IM_COL32(255, 255, 255, 6), 6);
  if (selected) dl->AddRectFilled(ImVec2(p.x, p.y + 14), ImVec2(p.x + 5, p.y + h - 14), kAccent, 3);
  ImFont* f = selected ? fonts_.bold : fonts_.regular;
  draw_text(dl, f, ImVec2(p.x + 26, p.y + (h - f->FontSize) * 0.5f), selected ? IM_COL32_WHITE : kText, label);
  advance_to(p.x, p.y + h + 4);
  ImGui::PopID();
  return clicked;
}

bool Panel::button(const char* label, bool primary, float width, bool danger) {
  ImGui::PushID(label);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const ImVec2 ts = text_size(fonts_.bold, label);
  const float w = width > 0 ? width : ts.x + 64, h = 60.0f;
  const bool clicked = interact(ImGui::InvisibleButton("##btn", ImVec2(w, h)));
  const bool hover = ImGui::IsItemHovered();
  const ImU32 bg = danger ? (hover ? kDangerHover : kDanger)
                   : primary ? (hover ? kAccentHover : kAccent)
                             : (hover ? kButtonHover : kButton);
  dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), bg, 6);
  draw_text(dl, fonts_.bold, ImVec2(p.x + (w - ts.x) * 0.5f, p.y + (h - ts.y) * 0.5f), IM_COL32_WHITE, label);
  ImGui::PopID();
  return clicked;
}

bool Panel::preset_card(const PresetEntry& e, bool selected, float width, float height) {
  ImGui::PushID(e.path.c_str());
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const bool clicked = interact(ImGui::InvisibleButton("##card", ImVec2(width, height)));
  dl->AddRectFilled(p, ImVec2(p.x + width, p.y + height), ImGui::IsItemHovered() ? kCardHover : kCard, 8);
  if (selected) dl->AddRect(p, ImVec2(p.x + width, p.y + height), kAccent, 8, 0, 3.0f);
  const std::string title = fit_lines(fonts_.bold, e.preset.name, width - 44 - (selected && modified() ? 120 : 0), 1);
  draw_text(dl, fonts_.bold, ImVec2(p.x + 22, p.y + 18), selected ? IM_COL32_WHITE : kText, title.c_str());
  if (selected && modified()) {
    const ImVec2 ms = text_size(fonts_.small, "modified");
    draw_text(dl, fonts_.small, ImVec2(p.x + width - ms.x - 20, p.y + 22), kAccent, "modified");
  }
  const std::string desc = fit_lines(fonts_.small, e.preset.description, width - 44, 2);
  draw_text(dl, fonts_.small, ImVec2(p.x + 22, p.y + 26 + fonts_.bold->FontSize), kDim, desc.c_str(), width - 44);
  ImGui::PopID();
  return clicked;
}

bool Panel::switch_row(const char* label, const char* desc, bool on) {
  ImGui::PushID(label);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const float w = ImGui::GetContentRegionAvail().x, h = 104.0f;
  const bool clicked = interact(ImGui::InvisibleButton("##switch", ImVec2(w, h)));
  dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), ImGui::IsItemHovered() ? kCardHover : kCard, 8);
  draw_text(dl, fonts_.bold, ImVec2(p.x + 24, p.y + 18), kText, label);
  draw_text(dl, fonts_.small, ImVec2(p.x + 24, p.y + 26 + fonts_.bold->FontSize), kDim, desc, w - 160);
  toggle_switch(ImVec2(p.x + w - 24, p.y + h * 0.5f), on);
  advance_to(p.x, p.y + h + 4);
  ImGui::PopID();
  return clicked;
}

void Panel::page_title(const char* title, const char* subtitle) {
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 p = ImGui::GetCursorScreenPos();
  draw_text(dl, fonts_.title, p, IM_COL32_WHITE, title);
  float y = p.y + fonts_.title->FontSize + 8;
  if (subtitle) {
    const float wrap = ImGui::GetContentRegionAvail().x;
    draw_text(dl, fonts_.small, ImVec2(p.x, y), kDim, subtitle, wrap);
    y += text_size(fonts_.small, subtitle, wrap).y + 4;
  }
  advance_to(p.x, y + 16);
}

void Panel::section(const char* title) {
  const ImVec2 p = ImGui::GetCursorScreenPos();
  draw_text(ImGui::GetWindowDrawList(), fonts_.bold, ImVec2(p.x, p.y + 34), kDim, title);
  advance_to(p.x, p.y + 34 + fonts_.bold->FontSize + 14);
}

void Panel::note(const char* text, ImU32 colour) {
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const float wrap = ImGui::GetContentRegionAvail().x;
  draw_text(ImGui::GetWindowDrawList(), fonts_.small, p, colour ? colour : kDim, text, wrap);
  advance_to(p.x, p.y + text_size(fonts_.small, text, wrap).y + 20);
}

void Panel::command_row(const char* cmd, const char* desc) {
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const float w = ImGui::GetContentRegionAvail().x;
  const float h = 16.0f + fonts_.bold->FontSize + 6.0f + fonts_.small->FontSize + 18.0f;
  draw_text(dl, fonts_.bold, ImVec2(p.x, p.y + 16), kAccent, cmd);
  draw_text(dl, fonts_.small, ImVec2(p.x, p.y + 22 + fonts_.bold->FontSize), kDim, desc, w);
  dl->AddLine(ImVec2(p.x, p.y + h - 0.5f), ImVec2(p.x + w, p.y + h - 0.5f), kLine, 1.0f);
  advance_to(p.x, p.y + h);
}

void Panel::code_block(const std::string& text) {
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const float w = ImGui::GetContentRegionAvail().x;
  const ImVec2 ts = text_size(fonts_.small, text.c_str(), w - 48);
  dl->AddRectFilled(p, ImVec2(p.x + w, p.y + ts.y + 44), kCard, 8);
  draw_text(dl, fonts_.small, ImVec2(p.x + 24, p.y + 22), kText, text.c_str(), w - 48);
  advance_to(p.x, p.y + ts.y + 44 + 20);
}

void Panel::about_card(const char* name, const std::string& version_line) {
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const float w = ImGui::GetContentRegionAvail().x;
  const float h = 28 + fonts_.bold->FontSize + 8 + 2 * (fonts_.small->FontSize + 6) + 22;
  dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), kCard, 8);
  float y = p.y + 28;
  draw_text(dl, fonts_.bold, ImVec2(p.x + 28, y), IM_COL32_WHITE, name);
  y += fonts_.bold->FontSize + 8;
  draw_text(dl, fonts_.small, ImVec2(p.x + 28, y), kDim, version_line.c_str());
  y += fonts_.small->FontSize + 6;
  draw_text(dl, fonts_.small, ImVec2(p.x + 28, y), kDim, "Developer: HresTonoseZ");
  advance_to(p.x, p.y + h + 4);
}

// Steam-style scrolling: press on empty space and drag up or down; a flick
// keeps coasting. Call inside the scrolling child, after its items.
void Panel::drag_scroll() {
  ImGuiIO& io = ImGui::GetIO();
  const float dt = std::max(io.DeltaTime, 1e-3f);
  if (ImGui::IsMouseClicked(0) && ImGui::IsWindowHovered() && !ImGui::IsAnyItemHovered()) {
    dragging_ = true;
    scroll_vel_ = 0;
  }
  if (dragging_) {
    if (ImGui::IsMouseDown(0)) {
      const float dy = io.MouseDelta.y;
      ImGui::SetScrollY(ImGui::GetScrollY() - dy);
      scroll_vel_ = 0.6f * scroll_vel_ + 0.4f * (-dy / dt);
    } else {
      dragging_ = false;
    }
  } else if (std::fabs(scroll_vel_) > 30.0f) {
    const float y = ImGui::GetScrollY() + scroll_vel_ * dt;
    ImGui::SetScrollY(y);
    scroll_vel_ *= std::exp(-dt * 5.0f);
    if (y <= 0.0f || y >= ImGui::GetScrollMaxY()) scroll_vel_ = 0;
  } else {
    scroll_vel_ = 0;
  }
}

// ----------------------------------------------------------------- pages --

void Panel::draw_sidebar(float width, float height) {
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 o = ImGui::GetCursorScreenPos();
  dl->AddRectFilled(o, ImVec2(o.x + width, o.y + height), kSide);

  const float pad = 28.0f, inner = width - 2 * pad;
  draw_text(dl, fonts_.title, ImVec2(o.x + pad, o.y + 36), IM_COL32_WHITE, "FrameFX");

  bool ok = false;
  const std::string status = status_line(&ok);
  float y = o.y + 44 + fonts_.title->FontSize;
  dl->AddCircleFilled(ImVec2(o.x + pad + 8, y + fonts_.small->FontSize * 0.5f + 1), 7, ok ? kGreen : kWarn, 16);
  draw_text(dl, fonts_.small, ImVec2(o.x + pad + 26, y), ok ? kText : kWarn, status.c_str(), inner - 26);
  y += text_size(fonts_.small, status.c_str(), inner - 26).y + 6;

  const std::string preset = fit_lines(fonts_.small, state_.preset.name + (modified() ? " (modified)" : ""), inner, 1);
  draw_text(dl, fonts_.small, ImVec2(o.x + pad, y), kDim, preset.c_str());

  advance_to(o.x + pad - 8, y + fonts_.small->FontSize + 30);
  for (int i = 0; i < page_count(); ++i)
    if (nav_item(kPages[i], page_ == i, inner + 16)) page_ = i;

  // Master switch pinned to the bottom of the sidebar.
  const float by = o.y + height - 120;
  dl->AddLine(ImVec2(o.x + pad, by), ImVec2(o.x + width - pad, by), kLine, 1.0f);
  ImGui::SetCursorScreenPos(ImVec2(o.x + pad, by + 12));
  if (interact(ImGui::InvisibleButton("##master", ImVec2(inner, 96)))) {
    state_.enabled = !state_.enabled;
    mark_params();
  }
  draw_text(dl, fonts_.bold, ImVec2(o.x + pad, by + 24), kText, "Processing");
  draw_text(dl, fonts_.small, ImVec2(o.x + pad, by + 30 + fonts_.bold->FontSize), kDim, state_.enabled ? "on" : "off");
  toggle_switch(ImVec2(o.x + width - pad, by + 60), state_.enabled);
  advance_to(o.x, o.y + height);
}

void Panel::preset_grid(PresetGroup group) {
  const float avail = ImGui::GetContentRegionAvail().x;
  const int cols = 3;
  const float gap = 20.0f, cw = (avail - gap * (cols - 1)) / cols, ch = 128.0f;
  const ImVec2 start = ImGui::GetCursorScreenPos();
  int i = 0;
  const PresetEntry* clicked = nullptr;
  for (const PresetEntry& e : presets_) {
    const PresetGroup g = e.user ? PresetGroup::User : e.game ? PresetGroup::Games : PresetGroup::BuiltIn;
    if (g != group) continue;
    ImGui::SetCursorScreenPos(ImVec2(start.x + (i % cols) * (cw + gap), start.y + (i / cols) * (ch + gap)));
    if (preset_card(e, e.path == state_.preset_file, cw, ch)) clicked = &e;
    ++i;
  }
  const int rows = (i + cols - 1) / cols;
  advance_to(start.x, start.y + rows * (ch + gap));
  if (clicked) load_preset(*clicked);  // after the loop: loading does not touch presets_, but stay safe
}

void Panel::preset_actions() {
  ImGui::Dummy(ImVec2(1, 8));
  if (button("Save as new", true)) ask_name(Naming::SaveNew, state_.preset.name);
  if (current_is_user()) {
    if (modified()) {
      ImGui::SameLine(0, 16);
      if (button("Save changes", false)) save_changes();
    }
    ImGui::SameLine(0, 16);
    if (button("Rename", false)) ask_name(Naming::Rename, loaded_.name);
    ImGui::SameLine(0, 16);
    const bool confirming = now_s_ < confirm_delete_until_s_;
    if (confirming) {
      // Second click within a few seconds really deletes.
      ImDrawList* dl = ImGui::GetWindowDrawList();
      const ImVec2 p = ImGui::GetCursorScreenPos();
      const char* label = "Confirm delete";
      const ImVec2 ts = text_size(fonts_.bold, label);
      const float w = ts.x + 64, h = 60.0f;
      const bool confirmed = interact(ImGui::InvisibleButton("##confirm", ImVec2(w, h)));
      dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), kDanger, 6);
      draw_text(dl, fonts_.bold, ImVec2(p.x + 32, p.y + (h - ts.y) * 0.5f), IM_COL32_WHITE, label);
      if (confirmed) delete_current();
    } else if (button("Delete", false)) {
      confirm_delete_until_s_ = now_s_ + 4.0;
    }
  }
}

void Panel::page_home() {
  page_title("Home");
  if (switch_row("Start with the headset",
                 "Opens this window with your settings every time the headset starts. Closing it turns it off.",
                 autostart_))
    set_autostart_async(!autostart_);
  section("Built-in presets");
  preset_grid(PresetGroup::BuiltIn);

  section("Game presets");
  preset_grid(PresetGroup::Games);

  section("My presets");
  if (std::none_of(presets_.begin(), presets_.end(), [](const PresetEntry& e) { return e.user; }))
    note("None yet. Adjust the sliders and press Save as new.");
  else
    preset_grid(PresetGroup::User);
  preset_actions();
}

void Panel::page_detail() {
  fxp::Preset& p = state_.preset;
  page_title("Sharpness and detail");
  if (slider_row("Sharpness", "Contrast-adaptive, luma only. 1 = full, up to 3 = extra strong", &p.sharpen.strength,
                 rng::kSharpen, "%.2f", kAccent))
    mark_params();
  if (slider_row("Lens centre only", "Keeps the lens edges soft", &p.sharpen.center_weight, rng::kCenterWeight, "%.2f",
                 kAccent))
    mark_params();
  if (slider_row("Anti-halo", "Removes bright outlines around edges", &p.sharpen.anti_halo, rng::kAntiHalo, "%.2f",
                 kAccent))
    mark_params();
  section("Banding");
  if (slider_row("Debanding", "Smooths steps in skies and shadows", &p.deband.strength, rng::kDeband, "%.2f", kAccent))
    mark_params();
  if (slider_row("Dithering", "Fine noise against banding after colour grading", &p.deband.dither, rng::kDither, "%.2f",
                 kAccent))
    mark_params();
  section("Less GPU load");
  if (switch_row("Lighter lens edges",
                 "No debanding or sharpening towards the lens edges, where the lenses blur anyway. 5-17% less GPU "
                 "time for FrameFX.",
                 state_.lite_edges)) {
    state_.lite_edges = !state_.lite_edges;
    mark_params();
  }
  if (switch_row("Lighter when hot", "The same, but only while the GPU is above 75 \xC2\xB0" "C, until it is back under 70.",
                 state_.lite_when_hot)) {
    state_.lite_when_hot = !state_.lite_when_hot;
    mark_params();
  }
}

void Panel::page_color() {
  fxp::Preset& p = state_.preset;
  page_title("Colour");
  if (slider_row("Exposure", "Brightness in EV stops", &p.color.exposure, rng::kExposure, "%+.2f EV", kAccent))
    mark_colour();
  if (slider_row("Contrast", nullptr, &p.color.contrast, rng::kContrast, "%+.2f", kAccent)) mark_colour();
  if (slider_row("Saturation", nullptr, &p.color.saturation, rng::kSaturation, "%+.2f", kAccent)) mark_colour();
  if (slider_row("Vibrance", "Boosts muted colours, keeps skin tones natural", &p.color.vibrance, rng::kVibrance,
                 "%+.2f", kAccent))
    mark_colour();
  if (slider_row("Temperature", "Left cooler, right warmer", &p.color.temperature, rng::kTemperature, "%+.2f", kWarn))
    mark_colour();
  if (slider_row("Tint", "Left greener, right more magenta", &p.color.tint, rng::kTint, "%+.2f", kMagenta))
    mark_colour();
  if (slider_row("Blue light filter", "Easier on the eyes in the evening", &p.color.blue_filter, rng::kBlueFilter,
                 "%.2f", kWarn))
    mark_colour();
}

void Panel::page_tone() {
  fxp::Preset& p = state_.preset;
  page_title("Levels and tones");
  if (slider_row("Black point", "What counts as black", &p.levels.black, rng::kBlack, "%.3f", kAccent)) mark_colour();
  if (slider_row("White point", "What counts as white", &p.levels.white, rng::kWhite, "%.3f", kAccent)) mark_colour();
  if (slider_row("Gamma", "Midtone brightness", &p.levels.gamma, rng::kGamma, "%.2f", kAccent)) mark_colour();

  const char* names[3] = {"Red", "Green", "Blue"};
  const ImU32 fills[3] = {kRed, kGreenCh, kBlueCh};
  struct Group {
    const char* title;
    std::array<float, 3>* v;
    fxp::Range r;
    const char* fmt;
  } groups[3] = {{"Shadows (lift)", &p.tone.lift, rng::kLift, "%+.3f"},
                 {"Midtones (gamma)", &p.tone.gamma, rng::kToneGamma, "%.2f"},
                 {"Highlights (gain)", &p.tone.gain, rng::kGain, "%.2f"}};
  for (Group& g : groups) {
    section(g.title);
    ImGui::PushID(g.title);
    for (int c = 0; c < 3; ++c)
      if (slider_row(names[c], nullptr, &(*g.v)[size_t(c)], g.r, g.fmt, fills[c])) mark_colour();
    ImGui::PopID();
  }
}

void Panel::page_developers() {
  page_title("Developers", "Control FrameFX from your own apps and scripts. Every command prints one JSON object.");
  section("Commands");
  command_row("framefx status", "State, layer and current settings");
  command_row("framefx enable · disable · toggle", "Processing on or off");
  command_row("framefx presets · preset vivid", "List presets / load one by id or name");
  command_row("framefx get · set sharpen.strength 1.2", "Read the settings / change one (keys as in framefx get)");
  command_row("framefx set tone.gain 1,1,1.1", "Three values for lift, gamma and gain (red, green, blue)");
  command_row("framefx reset", "Back to the Neutral preset");
  command_row("framefx autostart on · off", "Start with the headset: settings stay active while SteamVR runs");
  command_row("framefx update [--install]", "Check GitHub releases for a newer version, or install it");
  command_row("framefx rollback", "Go back to the version before the last update");
  ImGui::Dummy(ImVec2(1, 16));
  note("Path: ~/.local/bin/framefx. Exit code 0 on success, 1 on error (see \"error\"), 2 on bad usage. "
       "Add --pretty for indented JSON. Processing runs while this window is open; changes show up here at once.");
  section("Current settings");
  nlohmann::json j = nlohmann::json::parse(fxp::state_to_json(state_));
  tidy(j);
  code_block(j.dump(2));
}

// The version kept in app.previous/ by the installer for a rollback ("" if none).
// The program runs from ~/.local/share/<app>/app, so it is next to exe_dir.
static std::string previous_version(const std::string& exe_dir) {
  std::ifstream f(exe_dir + "/../app.previous/VERSION");
  std::string v;
  std::getline(f, v);
  while (!v.empty() && (v.back() == '\r' || v.back() == ' ')) v.pop_back();
  return v;
}

void Panel::page_about() {
  page_title("About");
  const std::string commit = short_sha(kFrameFxCommit);
  about_card("FrameFX", std::string("Version ") + kFrameFxVersion + (commit.empty() ? "" : " · build " + commit));

  UpdateInfo u;
  {
    std::lock_guard<std::mutex> l(upd_mu_);
    u = upd_;
  }
  section("Updates");
  const bool checking = u.state == UpdateInfo::State::Checking;
  std::string text = "Get the newest release from GitHub.";
  ImU32 colour = 0;
  if (checking)
    text = "Checking GitHub...";
  else if (u.state == UpdateInfo::State::Done && !u.ok)
    text = u.error, colour = kWarn;
  else if (u.state == UpdateInfo::State::Done && u.available)
    text = "A new version is available: " + u.latest, colour = kGreen;
  else if (u.state == UpdateInfo::State::Done)
    text = "You have the newest version.";
  note(text.c_str(), colour);
  if (updating_) {
    draw_update_progress();
  } else if (u.state == UpdateInfo::State::Done && u.ok && u.available) {
    if (button("Update now", true)) start_update();
  } else if (button(checking ? "Checking..." : "Check for updates", false) && !checking) {
    check_update();
  }
  const std::string previous = previous_version(exe_dir_);
  if (!previous.empty()) {
    section("Rollback");
    note(("Version " + previous + " is kept from before the last update. Going back closes this window and "
          "opens it again.").c_str());
    if (button(("Go back to " + previous).c_str(), false)) {
      const std::string cmd = "setsid '" + exe_dir_ + "/framefx-panel' rollback >/dev/null 2>&1 < /dev/null &";
      if (std::system(cmd.c_str()) == 0)
        quit_ = true;
      else
        toast("Could not start the rollback");
    }
  }

  section("Uninstall");
  note("Removes FrameFX and its settings from the headset. Restart SteamVR afterwards.");
  if (now_s_ < confirm_uninstall_until_s_) {
    if (button("Confirm uninstall", false, 0, true)) {
      const std::string script = exe_dir_ + "/uninstall.sh";
      // In a scope of its own: the uninstaller closes this window, and systemd would stop it with the window.
      const std::string cmd = "{ if command -v systemd-run >/dev/null; then systemd-run --user --scope --collect "
                              "--quiet -- bash '" + script + "'; else setsid bash '" + script +
                              "'; fi; } >/dev/null 2>&1 < /dev/null &";
      if (access(script.c_str(), R_OK) == 0 && std::system(cmd.c_str()) == 0)
        quit_ = true;
      else
        toast("Could not start the uninstaller");
      confirm_uninstall_until_s_ = 0;
    }
    ImGui::SameLine(0, 16);
    if (button("Cancel", false)) confirm_uninstall_until_s_ = 0;
  } else if (button("Uninstall", false)) {
    confirm_uninstall_until_s_ = now_s_ + 5.0;
  }
}

void Panel::draw() {
  ImGuiIO& io = ImGui::GetIO();
  hovered_now_ = 0;
  ImGui::SetNextWindowPos(ImVec2(0, 0));
  ImGui::SetNextWindowSize(io.DisplaySize);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(16, 0));
  ImGui::PushStyleColor(ImGuiCol_WindowBg, ImGui::ColorConvertU32ToFloat4(kBg));
  ImGui::Begin("FrameFX", nullptr,
               ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                   ImGuiWindowFlags_NoScrollWithMouse);

  const float sidebar_w = io.DisplaySize.x < 1100.0f ? 300.0f : 380.0f;
  draw_sidebar(sidebar_w, io.DisplaySize.y);

  ImGui::SetCursorScreenPos(ImVec2(sidebar_w, 0));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(56, 44));
  ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
  ImGui::BeginChild("content", ImVec2(io.DisplaySize.x - sidebar_w, io.DisplaySize.y),
                    ImGuiChildFlags_AlwaysUseWindowPadding, ImGuiWindowFlags_None);
  switch (page_) {
    case 0: page_home(); break;
    case 1: page_detail(); break;
    case 2: page_color(); break;
    case 3: page_tone(); break;
    case 4: page_developers(); break;
    default: page_about(); break;
  }
  ImGui::Dummy(ImVec2(1, 40));
  drag_scroll();
  ImGui::EndChild();
  ImGui::PopStyleColor();
  ImGui::PopStyleVar();

  naming_dialog();

  if (!toast_.empty() && now_s_ < toast_until_s_) {
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    const ImVec2 ts = text_size(fonts_.regular, toast_.c_str());
    const ImVec2 a(io.DisplaySize.x - ts.x - 80, io.DisplaySize.y - ts.y - 70);
    dl->AddRectFilled(a, ImVec2(a.x + ts.x + 48, a.y + ts.y + 32), kCardHover, 8);
    draw_text(dl, fonts_.regular, ImVec2(a.x + 24, a.y + 16), kText, toast_.c_str());
  }

  ImGui::End();
  ImGui::PopStyleColor();
  ImGui::PopStyleVar(2);

  if (!preview_) save_ui();
  // A tick when the pointer moves onto a different control.
  if (hovered_now_ && hovered_now_ != hovered_last_) feedback(Feedback::Hover);
  hovered_last_ = hovered_now_;
  if (!ImGui::IsAnyItemActive()) step_slider_ = 0;
}

bool Panel::interact(bool pressed) {
  if (ImGui::IsItemHovered()) hovered_now_ = ImGui::GetItemID();
  return pressed;
}

// ------------------------------------------------------------------ tick --

bool Panel::tick(double now_s) {
  now_s_ = now_s;
  bool redraw = dragging_ || scroll_vel_ != 0.0f;  // keep coasting
  if (updating_ && now_s >= update_read_s_ + 0.2) {
    update_read_s_ = now_s;
    std::string p;
    {
      std::ifstream f(update_progress_file());
      std::getline(f, p);
    }
    if (p != update_progress_) {
      update_progress_ = p;
      redraw = true;
    }
    if (p.rfind("failed ", 0) == 0) {
      updating_ = false;
      toast("Update failed: " + p.substr(7), 8.0);
    }
  }

  // Picks up changes made through the API (unless the user is editing here).
  if (now_s - last_state_check_s_ >= 0.25 && !save_pending_ && !ImGui::IsAnyItemActive()) {
    last_state_check_s_ = now_s;
    const long long before = state_mtime_;
    reload_state_if_changed();
    if (state_mtime_ != before) redraw = true;
  }
  {
    std::lock_guard<std::mutex> l(upd_mu_);
    if (upd_changed_) upd_changed_ = false, redraw = true;
    if (!autostart_error_.empty()) {
      toast("Error: " + autostart_error_, 5.0);
      autostart_error_.clear();
    }
    // Follow the real setting (also changes made through the API).
    if (!autostart_busy_ && now_s >= autostart_tap_until_s_ && now_s - autostart_check_s_ >= 1.0) {
      autostart_check_s_ = now_s;
      const bool real = autostart::enabled("framefx");
      if (real != autostart_) autostart_ = real, redraw = true;
    }
  }

  // The LUT bake is ~36k evaluations; cap it at 30 Hz while dragging.
  if (colour_dirty_ && now_s - last_apply_s_ >= 1.0 / 30.0) {
    applier_.apply(shm_, state_, true);
    colour_dirty_ = params_dirty_ = false;
    last_apply_s_ = now_s;
  } else if (params_dirty_) {
    applier_.apply(shm_, state_, false);
    params_dirty_ = false;
  }
  // Wakes the layer (after the settings above are in place) or lets it sleep.
  if (shm_) shm_->processing_wanted.store(state_.enabled ? 1u : 0u, std::memory_order_release);

  if (save_pending_ && now_s - last_change_s_ > 1.0) {
    fxp::make_dirs(fxp::config_dir());
    if (fxp::write_text_file_atomic(fxp::state_file(), fxp::state_to_json(state_))) {
      save_pending_ = false;
      state_mtime_ = state_mtime();  // our own write, not an API change
    }
  }

  bool ok = false;
  const std::string status = status_line(&ok);
  if (status != last_status_) {
    last_status_ = status;
    redraw = true;
  }
  if (!toast_.empty() && now_s >= toast_until_s_) {
    toast_.clear();
    redraw = true;
  }
  if (confirm_uninstall_until_s_ > 0 && now_s >= confirm_uninstall_until_s_) {
    confirm_uninstall_until_s_ = 0;
    redraw = true;
  }
  if (confirm_delete_until_s_ > 0 && now_s >= confirm_delete_until_s_) {
    confirm_delete_until_s_ = 0;  // the "Confirm delete" button reverts
    redraw = true;
  }
  return redraw;
}
