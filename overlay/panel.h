// The FrameFX settings panel (Dear ImGui, styled after the SteamOS UI).
#pragma once

#include <string>
#include <vector>

#include "apply.h"
#include "framefx_shm.h"
#include "imgui.h"
#include "preset.h"
#include "shader_manager.h"

struct UiFonts {
  ImFont* regular = nullptr;
  ImFont* bold = nullptr;
  ImFont* title = nullptr;
  ImFont* small = nullptr;
};

class Panel {
 public:
  Panel(framefx::Shm* shm, const UiFonts& fonts);

  // Builds the ImGui frame. Call between ImGui::NewFrame() and ImGui::Render().
  void draw();

  // Pushes pending changes to the layer and persists them. Call every tick.
  // Returns true if the panel should be redrawn (e.g. status changed).
  bool tick(double now_s);

  // For snapshots: pick a page and load shader files without publishing anything.
  void set_page(int page) { page_ = page; }
  void prepare_preview();
  static int page_count();

 private:
  struct PresetEntry {
    std::string label;
    std::string description;
    std::string path;
    bool user = false;
  };

  // Pages.
  void draw_sidebar(float width, float height);
  void page_home();
  void page_detail();
  void page_color();
  void page_tone();
  void page_shaders();

  // Steam-style widgets. Each returns true when the value changed / was clicked.
  bool slider_row(const char* label, const char* desc, float* v, float lo, float hi, const char* fmt,
                  float neutral, ImU32 fill);
  bool toggle_row(const char* label, const char* desc, bool* v, float reserve_right = 0);
  bool nav_item(const char* label, bool selected, float width);
  bool button(const char* label, bool primary, float width = 0);
  bool arrow_button(const char* id, bool up);  // drawn triangle: the Steam font has no arrow glyphs
  bool chip(const char* label, bool selected);
  bool preset_card(const PresetEntry& e, bool selected, float width, float height);
  void page_title(const char* title, const char* subtitle = nullptr);
  void section(const char* title);
  bool toggle_switch(ImVec2 centre_right, bool on);  // draw only; returns `on`

  void reload_lists();
  void load_preset(const PresetEntry& e);
  void save_user_preset();
  bool ensure_shader_entries();
  void mark_colour();
  void mark_params();
  std::string status_line(bool* ok) const;

  framefx::Shm* shm_;
  UiFonts fonts_;
  framefx::StateApplier applier_;
  ShaderManager shaders_;
  framefx::RuntimeState state_;
  std::vector<PresetEntry> presets_;
  std::vector<std::string> luts_;
  int preset_idx_ = -1;
  int page_ = 0;

  bool colour_dirty_ = true;
  bool params_dirty_ = true;
  bool chain_dirty_ = true;
  bool save_pending_ = false;
  double last_change_s_ = 0;
  double last_apply_s_ = 0;
  double last_scan_s_ = -10;
  std::string last_status_;
  std::string toast_;
  double toast_until_s_ = 0;
  double now_s_ = 0;
};
