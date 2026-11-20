// The FrameFX settings panel (Dear ImGui, styled after the Steam Frame UI).
#pragma once

#include <functional>
#include <string>
#include <vector>

#include "apply.h"
#include "framefx_shm.h"
#include "imgui.h"
#include "preset.h"

struct UiFonts {
  ImFont* regular = nullptr;
  ImFont* bold = nullptr;
  ImFont* title = nullptr;
  ImFont* small = nullptr;
};

class Panel {
 public:
  // Opens a text keyboard (SteamVR's in VR). Returns false if none is available.
  using TextRequest = std::function<bool(const std::string& prompt, const std::string& initial)>;

  Panel(framefx::Shm* shm, const UiFonts& fonts);

  void set_text_request(TextRequest f) { text_request_ = std::move(f); }
  void on_text_entered(const std::string& text);
  void on_text_cancelled() { pending_ = Pending::None; }

  // Builds the ImGui frame. Call between ImGui::NewFrame() and ImGui::Render().
  void draw();

  // Pushes pending changes to the layer and persists them. Call every tick.
  // Returns true if the panel should be redrawn (e.g. status changed).
  bool tick(double now_s);

  // For snapshots: pick a page to render.
  void set_page(int page) { page_ = page; }
  static int page_count();

 private:
  struct PresetEntry {
    framefx::Preset preset;
    std::string path;
    bool user = false;
  };
  enum class Pending { None, SaveNew, Rename };

  // Pages.
  void draw_sidebar(float width, float height);
  void page_home();
  void page_detail();
  void page_color();
  void page_tone();
  void preset_grid(bool user);
  void preset_actions();

  // Steam-style widgets. Each returns true when the value changed / was clicked.
  bool slider_row(const char* label, const char* desc, float* v, const framefx::Range& r, const char* fmt,
                  ImU32 fill);
  bool toggle_row(const char* label, const char* desc, bool* v);
  bool nav_item(const char* label, bool selected, float width);
  bool button(const char* label, bool primary, float width = 0);
  bool preset_card(const PresetEntry& e, bool selected, float width, float height);
  void page_title(const char* title, const char* subtitle = nullptr);
  void section(const char* title);
  void note(const char* text);
  void toggle_switch(ImVec2 right_centre, bool on);

  // Presets.
  void reload_presets();
  void load_preset(const PresetEntry& e);
  bool current_is_user() const;
  bool modified() const;
  void save_new(const std::string& name);
  void save_changes();
  void rename_current(const std::string& name);
  void delete_current();
  void ask_name(Pending what, const std::string& initial);

  void mark_colour();
  void mark_params();
  void toast(const std::string& text, double seconds = 3.0);
  std::string status_line(bool* ok) const;

  framefx::Shm* shm_;
  UiFonts fonts_;
  framefx::StateApplier applier_;
  framefx::RuntimeState state_;
  framefx::Preset loaded_;  // the preset file's settings, to detect edits
  std::vector<PresetEntry> presets_;
  TextRequest text_request_;
  Pending pending_ = Pending::None;
  int page_ = 0;

  bool colour_dirty_ = true;
  bool params_dirty_ = true;
  bool save_pending_ = false;
  double last_change_s_ = 0;
  double last_apply_s_ = 0;
  double confirm_delete_until_s_ = 0;
  std::string last_status_;
  std::string toast_;
  double toast_until_s_ = 0;
  double now_s_ = 0;
};
