#include "panel.h"

#include <algorithm>
#include <cfloat>
#include <cstdio>
#include <cstring>

#include <dirent.h>
#include <unistd.h>

namespace fxp = framefx;

namespace {

// SteamOS palette.
const ImU32 kBg = IM_COL32(27, 31, 38, 250);
const ImU32 kSide = IM_COL32(17, 20, 25, 255);
const ImU32 kCard = IM_COL32(37, 42, 51, 255);
const ImU32 kCardHover = IM_COL32(47, 53, 64, 255);
const ImU32 kTrack = IM_COL32(61, 68, 80, 255);
const ImU32 kAccent = IM_COL32(26, 159, 255, 255);
const ImU32 kAccentSoft = IM_COL32(26, 159, 255, 45);
const ImU32 kText = IM_COL32(220, 222, 223, 255);
const ImU32 kDim = IM_COL32(139, 146, 154, 255);
const ImU32 kLine = IM_COL32(255, 255, 255, 16);
const ImU32 kGreen = IM_COL32(89, 191, 64, 255);
const ImU32 kWarn = IM_COL32(229, 161, 75, 255);
const ImU32 kError = IM_COL32(232, 99, 88, 255);
const ImU32 kRed = IM_COL32(232, 88, 88, 255);
const ImU32 kGreenCh = IM_COL32(96, 200, 96, 255);
const ImU32 kBlueCh = IM_COL32(80, 140, 255, 255);

const float kControlW = 600.0f;  // width of the control column in a row
const float kSidebarW = 380.0f;

const char* const kPages[] = {"Home", "Sharpness and detail", "Colour", "Levels and tones"};

std::vector<std::string> list_files(const std::string& dir, const char* ext) {
  std::vector<std::string> out;
  DIR* d = opendir(dir.c_str());
  if (!d) return out;
  const size_t elen = std::strlen(ext);
  while (dirent* e = readdir(d)) {
    std::string n = e->d_name;
    if (n.size() > elen && n.compare(n.size() - elen, elen, ext) == 0 && n != "schema.json") out.push_back(n);
  }
  closedir(d);
  std::sort(out.begin(), out.end());
  return out;
}

ImVec2 text_size(ImFont* f, const char* s, float wrap = 0.0f) {
  return f->CalcTextSizeA(f->FontSize, FLT_MAX, wrap, s);
}

void draw_text(ImDrawList* dl, ImFont* f, ImVec2 p, ImU32 c, const char* s, float wrap = 0.0f) {
  dl->AddText(f, f->FontSize, p, c, s, nullptr, wrap);
}

// Ends a custom widget: moves the cursor below it and validates the extent.
void advance_to(float x, float y) {
  ImGui::SetCursorScreenPos(ImVec2(x, y));
  ImGui::Dummy(ImVec2(1.0f, 0.0f));
}

// Word-wraps `s` to `wrap` pixels and keeps at most `max_lines`, ending with "..."
// when something was cut (whole lines only, never half a line).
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
      while (!out.empty() && (out.back() == ' ' || out.back() == ',' || out.back() == '.' || out.back() == ':'))
        out.pop_back();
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

}  // namespace

int Panel::page_count() { return int(sizeof(kPages) / sizeof(kPages[0])); }

Panel::Panel(fxp::Shm* shm, const UiFonts& fonts) : shm_(shm), fonts_(fonts) {
  state_ = fxp::load_state_or_default();
  reload_lists();
  for (size_t i = 0; i < presets_.size(); ++i)
    if (presets_[i].path == state_.preset_file) preset_idx_ = int(i);
}

// ------------------------------------------------------------------ data --

void Panel::reload_lists() {
  presets_.clear();
  const std::string builtin = fxp::data_dir() + "/presets";
  const std::string user = fxp::user_presets_dir();
  for (int pass = 0; pass < 2; ++pass) {
    const std::string& dir = pass == 0 ? builtin : user;
    std::vector<std::string> files = list_files(dir, ".json");
    std::stable_partition(files.begin(), files.end(), [](const std::string& f) { return f == "neutral.json"; });
    for (const std::string& f : files) {
      std::string text;
      fxp::Preset p;
      if (!fxp::read_text_file(dir + "/" + f, text) || !fxp::preset_from_json(text, p, nullptr)) continue;
      presets_.push_back({p.name, p.description, dir + "/" + f, pass == 1});
    }
  }
  luts_ = list_files(fxp::luts_dir(), ".cube");
}

void Panel::load_preset(const PresetEntry& e) {
  std::string text, err;
  fxp::Preset p;
  if (!fxp::read_text_file(e.path, text) || !fxp::preset_from_json(text, p, &err)) {
    toast_ = "Could not load the preset: " + err;
    toast_until_s_ = now_s_ + 4;
    return;
  }
  state_.preset = p;
  state_.preset_file = e.path;
  colour_dirty_ = params_dirty_ = save_pending_ = true;
  last_change_s_ = now_s_;
}

void Panel::save_user_preset() {
  const std::string dir = fxp::user_presets_dir();
  if (!fxp::make_dirs(dir)) {
    toast_ = "Could not create the presets folder";
    toast_until_s_ = now_s_ + 4;
    return;
  }
  for (int n = 1; n < 1000; ++n) {
    const std::string path = dir + "/custom-" + std::to_string(n) + ".json";
    if (access(path.c_str(), F_OK) == 0) continue;
    fxp::Preset p = state_.preset;
    p.name = "Custom " + std::to_string(n);
    p.description = "Saved from the panel";
    if (!fxp::write_text_file_atomic(path, fxp::preset_to_json(p))) break;
    state_.preset.name = p.name;
    state_.preset_file = path;
    reload_lists();
    for (size_t i = 0; i < presets_.size(); ++i)
      if (presets_[i].path == path) preset_idx_ = int(i);
    save_pending_ = true;
    toast_ = "Saved: " + p.name;
    toast_until_s_ = now_s_ + 3;
    return;
  }
  toast_ = "Could not save the preset";
  toast_until_s_ = now_s_ + 4;
}

void Panel::mark_colour() {
  colour_dirty_ = save_pending_ = true;
  last_change_s_ = now_s_;
}

void Panel::mark_params() {
  params_dirty_ = save_pending_ = true;
  last_change_s_ = now_s_;
}

std::string Panel::status_line(bool* ok) const {
  *ok = false;
  fxp::Stats st;
  if (!shm_ || !fxp::seq_read(shm_->stats, st) || st.status == fxp::kLayerNotSeen)
    return "Layer not started yet. Restart SteamVR.";
  const double age_s = double(fxp::monotonic_ns() - st.update_ns) / 1e9;
  if (st.status == fxp::kLayerPassthrough) return "Layer off (kill switch or crash guard)";
  if (st.status == fxp::kLayerError) return "Layer error, see logs/layer.log";
  if (age_s > 1.5) return "The compositor is not presenting frames";
  *ok = true;
  char buf[160];
  std::snprintf(buf, sizeof(buf), "Running · %.2f ms GPU%s", st.gpu_ms,
                st.pass_mode == fxp::kPassSeparate ? " · fallback mode" : "");
  return buf;
}

// --------------------------------------------------------------- widgets --

bool Panel::toggle_switch(ImVec2 right_centre, bool on) {
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const float w = 76, h = 40;
  const ImVec2 a(right_centre.x - w, right_centre.y - h * 0.5f);
  dl->AddRectFilled(a, ImVec2(a.x + w, a.y + h), on ? kAccent : kTrack, h * 0.5f);
  const float kx = on ? a.x + w - h * 0.5f : a.x + h * 0.5f;
  dl->AddCircleFilled(ImVec2(kx, right_centre.y), h * 0.5f - 5, on ? IM_COL32_WHITE : kText, 32);
  return on;
}

bool Panel::slider_row(const char* label, const char* desc, float* v, float lo, float hi, const char* fmt,
                       float neutral, ImU32 fill) {
  ImGui::PushID(label);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const float w = ImGui::GetContentRegionAvail().x;
  const float x1 = p.x + w;
  const float label_w = w - kControlW - 32;
  const float h = row_height(fonts_.regular, fonts_.small, desc, label_w);

  const float ly = p.y + (desc ? 16.0f : (h - fonts_.regular->FontSize) * 0.5f);
  draw_text(dl, fonts_.regular, ImVec2(p.x, ly), kText, label);
  if (desc) draw_text(dl, fonts_.small, ImVec2(p.x, ly + fonts_.regular->FontSize + 6), kDim, desc, label_w);

  const float val_w = 120.0f;
  const float tx0 = x1 - kControlW, tx1 = x1 - val_w - 20, ty = p.y + h * 0.5f;
  ImGui::SetCursorScreenPos(ImVec2(tx0 - 20, p.y));
  ImGui::InvisibleButton("##slider", ImVec2(tx1 - tx0 + 40, h));
  bool changed = false;
  if (ImGui::IsItemActive()) {
    const float t = std::clamp((ImGui::GetIO().MousePos.x - tx0) / (tx1 - tx0), 0.0f, 1.0f);
    const float nv = lo + t * (hi - lo);
    if (nv != *v) {
      *v = nv;
      changed = true;
    }
  }
  const bool hot = ImGui::IsItemHovered() || ImGui::IsItemActive();

  const float t = std::clamp((*v - lo) / (hi - lo), 0.0f, 1.0f);
  const float z = std::clamp((neutral - lo) / (hi - lo), 0.0f, 1.0f);
  const float span = tx1 - tx0;
  dl->AddRectFilled(ImVec2(tx0, ty - 4), ImVec2(tx1, ty + 4), kTrack, 4);
  const float a = tx0 + span * std::min(z, t), b = tx0 + span * std::max(z, t);
  if (b > a) dl->AddRectFilled(ImVec2(a, ty - 4), ImVec2(b, ty + 4), fill, 4);
  if (z > 0.0f && z < 1.0f) dl->AddRectFilled(ImVec2(tx0 + span * z - 1, ty - 11), ImVec2(tx0 + span * z + 1, ty + 11), kDim);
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

bool Panel::toggle_row(const char* label, const char* desc, bool* v) {
  ImGui::PushID(label);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const float w = ImGui::GetContentRegionAvail().x;
  const float desc_w = w - 140;
  const float h = row_height(fonts_.regular, fonts_.small, desc, desc_w);
  const float x1 = p.x + w;

  ImGui::SetNextItemAllowOverlap();  // let buttons drawn on top of the row take clicks
  ImGui::InvisibleButton("##row", ImVec2(w, h));
  const bool clicked = ImGui::IsItemClicked();
  if (clicked) *v = !*v;
  if (ImGui::IsItemHovered()) dl->AddRectFilled(p, ImVec2(x1, p.y + h), IM_COL32(255, 255, 255, 6), 6);

  const float ly = p.y + (desc ? 16.0f : (h - fonts_.regular->FontSize) * 0.5f);
  draw_text(dl, fonts_.regular, ImVec2(p.x, ly), kText, label);
  if (desc) draw_text(dl, fonts_.small, ImVec2(p.x, ly + fonts_.regular->FontSize + 6), kDim, desc, desc_w);
  toggle_switch(ImVec2(x1, p.y + h * 0.5f), *v);

  dl->AddLine(ImVec2(p.x, p.y + h - 0.5f), ImVec2(x1, p.y + h - 0.5f), kLine, 1.0f);
  advance_to(p.x, p.y + h);
  ImGui::PopID();
  return clicked;
}

bool Panel::nav_item(const char* label, bool selected, float width) {
  ImGui::PushID(label);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const float h = 68.0f;
  ImGui::InvisibleButton("##nav", ImVec2(width, h));
  const bool clicked = ImGui::IsItemClicked();
  const bool hover = ImGui::IsItemHovered();
  if (selected || hover) dl->AddRectFilled(p, ImVec2(p.x + width, p.y + h), selected ? kCard : IM_COL32(255, 255, 255, 8), 6);
  if (selected) dl->AddRectFilled(ImVec2(p.x, p.y + 14), ImVec2(p.x + 5, p.y + h - 14), kAccent, 3);
  ImFont* f = selected ? fonts_.bold : fonts_.regular;
  draw_text(dl, f, ImVec2(p.x + 26, p.y + (h - f->FontSize) * 0.5f), selected ? IM_COL32_WHITE : kText, label);
  advance_to(p.x, p.y + h + 4);
  ImGui::PopID();
  return clicked;
}

bool Panel::button(const char* label, bool primary, float width) {
  ImGui::PushID(label);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const ImVec2 ts = text_size(fonts_.bold, label);
  const float w = width > 0 ? width : ts.x + 64, h = 60.0f;
  ImGui::InvisibleButton("##btn", ImVec2(w, h));
  const bool clicked = ImGui::IsItemClicked();
  const bool hover = ImGui::IsItemHovered(), active = ImGui::IsItemActive();
  ImU32 bg = primary ? kAccent : IM_COL32(61, 68, 80, 255);
  if (hover) bg = primary ? IM_COL32(64, 176, 255, 255) : IM_COL32(76, 84, 98, 255);
  if (active) bg = primary ? IM_COL32(20, 130, 214, 255) : IM_COL32(50, 56, 66, 255);
  dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), bg, 6);
  draw_text(dl, fonts_.bold, ImVec2(p.x + (w - ts.x) * 0.5f, p.y + (h - ts.y) * 0.5f), IM_COL32_WHITE, label);
  ImGui::PopID();
  return clicked;
}

bool Panel::chip(const char* label, bool selected) {
  ImGui::PushID(label);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const ImVec2 ts = text_size(fonts_.small, label);
  const float w = ts.x + 40, h = 48.0f;
  ImGui::InvisibleButton("##chip", ImVec2(w, h));
  const bool clicked = ImGui::IsItemClicked();
  const ImU32 bg = selected ? kAccent : (ImGui::IsItemHovered() ? kCardHover : kCard);
  dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), bg, h * 0.5f);
  draw_text(dl, fonts_.small, ImVec2(p.x + 20, p.y + (h - ts.y) * 0.5f), selected ? IM_COL32_WHITE : kText, label);
  ImGui::PopID();
  return clicked;
}

bool Panel::preset_card(const PresetEntry& e, bool selected, float width, float height) {
  ImGui::PushID(e.path.c_str());
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 p = ImGui::GetCursorScreenPos();
  ImGui::InvisibleButton("##card", ImVec2(width, height));
  const bool clicked = ImGui::IsItemClicked();
  const bool hover = ImGui::IsItemHovered();
  dl->AddRectFilled(p, ImVec2(p.x + width, p.y + height), hover ? kCardHover : kCard, 8);
  if (selected) dl->AddRect(p, ImVec2(p.x + width, p.y + height), kAccent, 8, 0, 3.0f);
  std::string title = e.label + (e.user ? "  ·  custom" : "");
  draw_text(dl, fonts_.bold, ImVec2(p.x + 22, p.y + 18), selected ? IM_COL32_WHITE : kText, title.c_str());
  const std::string desc = fit_lines(fonts_.small, e.description, width - 44, 2);
  draw_text(dl, fonts_.small, ImVec2(p.x + 22, p.y + 26 + fonts_.bold->FontSize), kDim, desc.c_str(), width - 44);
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
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 p = ImGui::GetCursorScreenPos();
  draw_text(dl, fonts_.bold, ImVec2(p.x, p.y + 34), kDim, title);
  advance_to(p.x, p.y + 34 + fonts_.bold->FontSize + 10);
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
  const float sy = o.y + 44 + fonts_.title->FontSize;
  dl->AddCircleFilled(ImVec2(o.x + pad + 8, sy + fonts_.small->FontSize * 0.5f + 1), 7, ok ? kGreen : kWarn, 16);
  draw_text(dl, fonts_.small, ImVec2(o.x + pad + 26, sy), ok ? kText : kWarn, status.c_str(), inner - 26);

  advance_to(o.x + pad - 8, sy + text_size(fonts_.small, status.c_str(), inner - 26).y + 36);
  for (int i = 0; i < page_count(); ++i)
    if (nav_item(kPages[i], page_ == i, inner + 16)) page_ = i;

  // Master switch pinned to the bottom of the sidebar.
  const float by = o.y + height - 120;
  dl->AddLine(ImVec2(o.x + pad, by), ImVec2(o.x + width - pad, by), kLine, 1.0f);
  ImGui::SetCursorScreenPos(ImVec2(o.x + pad, by + 12));
  ImGui::InvisibleButton("##master", ImVec2(inner, 96));
  if (ImGui::IsItemClicked()) {
    state_.enabled = !state_.enabled;
    mark_params();
  }
  draw_text(dl, fonts_.bold, ImVec2(o.x + pad, by + 24), kText, "Processing");
  draw_text(dl, fonts_.small, ImVec2(o.x + pad, by + 30 + fonts_.bold->FontSize), kDim,
            state_.enabled ? "on" : "off");
  toggle_switch(ImVec2(o.x + width - pad, by + 60), state_.enabled);
  advance_to(o.x, o.y + height);
}

void Panel::page_home() {
  page_title("Home", "Post-processing of the whole headset image: games, Steam, panels.");
  if (toggle_row("Processing", "Turns all effects on. Off = the image as without FrameFX.", &state_.enabled))
    mark_params();
  if (toggle_row("A/B comparison", "The right eye shows the unprocessed image.", &state_.bypass_right))
    mark_params();

  section("Presets");
  const float avail = ImGui::GetContentRegionAvail().x;
  const int cols = 3;
  const float gap = 20.0f, cw = (avail - gap * (cols - 1)) / cols, chh = 136.0f;
  const ImVec2 start = ImGui::GetCursorScreenPos();
  for (size_t i = 0; i < presets_.size(); ++i) {
    const int c = int(i) % cols, r = int(i) / cols;
    ImGui::SetCursorScreenPos(ImVec2(start.x + c * (cw + gap), start.y + r * (chh + gap)));
    if (preset_card(presets_[i], int(i) == preset_idx_, cw, chh)) {
      preset_idx_ = int(i);
      load_preset(presets_[i]);
    }
  }
  const int rows = int((presets_.size() + cols - 1) / cols);
  advance_to(start.x, start.y + rows * (chh + gap) + 16);

  if (button("Save as custom", true)) save_user_preset();
  ImGui::SameLine(0, 16);
  if (button("Reset all", false)) {
    state_.preset = fxp::Preset{};
    state_.preset.name = "Neutral";
    state_.preset_file.clear();
    preset_idx_ = -1;
    colour_dirty_ = params_dirty_ = save_pending_ = true;
  }
}

void Panel::page_detail() {
  fxp::Preset& p = state_.preset;
  page_title("Sharpness and detail");
  if (slider_row("Sharpness", "Contrast-adaptive, luma only", &p.sharpen.strength, 0, 1, "%.2f", 0, kAccent))
    mark_params();
  if (slider_row("Lens centre only", "Keeps the lens edges soft", &p.sharpen.center_weight, 0, 1, "%.2f", 0,
                 kAccent))
    mark_params();
  if (slider_row("Anti-halo", "Removes bright outlines around edges", &p.sharpen.anti_halo, 0, 1, "%.2f", 0, kAccent))
    mark_params();
  section("Banding");
  if (slider_row("Debanding", "Smooths steps in skies and shadows", &p.deband.strength, 0, 1, "%.2f", 0, kAccent))
    mark_params();
  if (slider_row("Dithering", "Fine noise against banding after colour grading", &p.deband.dither, 0, 1, "%.2f", 0, kAccent))
    mark_params();
}

void Panel::page_color() {
  fxp::Preset& p = state_.preset;
  page_title("Colour");
  if (slider_row("Exposure", "Brightness in EV stops", &p.color.exposure, -2, 2, "%+.2f EV", 0, kAccent)) mark_colour();
  if (slider_row("Contrast", nullptr, &p.color.contrast, -1, 1, "%+.2f", 0, kAccent)) mark_colour();
  if (slider_row("Saturation", nullptr, &p.color.saturation, -1, 1, "%+.2f", 0, kAccent)) mark_colour();
  if (slider_row("Vibrance", "Boosts muted colours, keeps skin tones natural", &p.color.vibrance, -1, 1, "%+.2f", 0, kAccent))
    mark_colour();
  if (slider_row("Temperature", "Left cooler, right warmer", &p.color.temperature, -1, 1, "%+.2f", 0, kWarn))
    mark_colour();
  if (slider_row("Tint", "Left greener, right more magenta", &p.color.tint, -1, 1, "%+.2f", 0,
                 IM_COL32(200, 110, 220, 255)))
    mark_colour();
  if (slider_row("Blue light filter", "Easier on the eyes in the evening", &p.color.blue_filter, 0, 1, "%.2f", 0, kWarn)) mark_colour();

  section("3D LUT (.cube)");
  if (chip("None", !p.lut)) {
    p.lut.reset();
    mark_colour();
  }
  for (const std::string& f : luts_) {
    ImGui::SameLine(0, 12);
    if (ImGui::GetCursorScreenPos().x + text_size(fonts_.small, f.c_str()).x + 40 >
        ImGui::GetWindowPos().x + ImGui::GetWindowWidth() - 40)
      ImGui::NewLine();
    if (chip(f.c_str(), p.lut && p.lut->file == f)) {
      p.lut = fxp::LutRef{f, p.lut ? p.lut->mix : 1.0f};
      mark_colour();
    }
  }
  ImGui::Dummy(ImVec2(1, 12));
  if (luts_.empty()) {
    const std::string hint = "Put .cube files into " + fxp::luts_dir();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 hp = ImGui::GetCursorScreenPos();
    draw_text(dl, fonts_.small, hp, kDim, hint.c_str(), ImGui::GetContentRegionAvail().x);
    advance_to(hp.x, hp.y + fonts_.small->FontSize * 2 + 8);
  }
  if (p.lut && slider_row("Mix", nullptr, &p.lut->mix, 0, 1, "%.2f", 0, kAccent)) mark_colour();
  if (!applier_.lut_error().empty()) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 ep = ImGui::GetCursorScreenPos();
    draw_text(dl, fonts_.small, ep, kError, applier_.lut_error().c_str(), ImGui::GetContentRegionAvail().x);
    advance_to(ep.x, ep.y + fonts_.small->FontSize + 12);
  }
}

void Panel::page_tone() {
  fxp::Preset& p = state_.preset;
  page_title("Levels and tones");
  if (slider_row("Black point", "What counts as black", &p.levels.black, 0, 0.2f, "%.3f", 0, kAccent)) mark_colour();
  if (slider_row("White point", "What counts as white", &p.levels.white, 0.8f, 1, "%.3f", 1, kAccent)) mark_colour();
  if (slider_row("Gamma", "Midtone brightness", &p.levels.gamma, 0.5f, 2, "%.2f", 1, kAccent)) mark_colour();

  const char* names[3] = {"Red", "Green", "Blue"};
  const ImU32 fills[3] = {kRed, kGreenCh, kBlueCh};
  struct Group {
    const char* title;
    std::array<float, 3>* v;
    float lo, hi, neutral;
    const char* fmt;
  } groups[3] = {{"Shadows (lift)", &p.tone.lift, -0.25f, 0.25f, 0.0f, "%+.3f"},
                 {"Midtones (gamma)", &p.tone.gamma, 0.5f, 2.0f, 1.0f, "%.2f"},
                 {"Highlights (gain)", &p.tone.gain, 0.5f, 2.0f, 1.0f, "%.2f"}};
  for (Group& g : groups) {
    section(g.title);
    ImGui::PushID(g.title);
    for (int c = 0; c < 3; ++c)
      if (slider_row(names[c], nullptr, &(*g.v)[size_t(c)], g.lo, g.hi, g.fmt, g.neutral, fills[c])) mark_colour();
    ImGui::PopID();
  }
}

void Panel::draw() {
  ImGuiIO& io = ImGui::GetIO();
  ImGui::SetNextWindowPos(ImVec2(0, 0));
  ImGui::SetNextWindowSize(io.DisplaySize);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(16, 0));
  ImGui::PushStyleColor(ImGuiCol_WindowBg, ImGui::ColorConvertU32ToFloat4(kBg));
  ImGui::Begin("FrameFX", nullptr,
               ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                   ImGuiWindowFlags_NoScrollWithMouse);

  draw_sidebar(kSidebarW, io.DisplaySize.y);

  ImGui::SetCursorScreenPos(ImVec2(kSidebarW, 0));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(56, 44));
  ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
  ImGui::BeginChild("content", ImVec2(io.DisplaySize.x - kSidebarW, io.DisplaySize.y),
                    ImGuiChildFlags_AlwaysUseWindowPadding, ImGuiWindowFlags_None);
  switch (page_) {
    case 0: page_home(); break;
    case 1: page_detail(); break;
    case 2: page_color(); break;
    default: page_tone(); break;
  }
  ImGui::Dummy(ImVec2(1, 40));
  ImGui::EndChild();
  ImGui::PopStyleColor();
  ImGui::PopStyleVar();

  // Toast, bottom-right.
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
}

// ------------------------------------------------------------------ tick --

bool Panel::tick(double now_s) {
  now_s_ = now_s;
  bool redraw = false;

  // The LUT bake is ~36k evaluations; cap it at 30 Hz while dragging.
  if (colour_dirty_ && now_s - last_apply_s_ >= 1.0 / 30.0) {
    applier_.apply(shm_, state_, true);
    colour_dirty_ = params_dirty_ = false;
    last_apply_s_ = now_s;
  } else if (params_dirty_) {
    applier_.apply(shm_, state_, false);
    params_dirty_ = false;
  }

  if (save_pending_ && now_s - last_change_s_ > 1.0) {
    fxp::make_dirs(fxp::config_dir());
    if (fxp::write_text_file_atomic(fxp::state_file(), fxp::state_to_json(state_))) save_pending_ = false;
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
  return redraw;
}
