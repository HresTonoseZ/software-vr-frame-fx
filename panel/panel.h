// The FrameFX settings panel (Dear ImGui, styled after the Steam Frame UI).
#pragma once

#include <functional>
#include <mutex>
#include <string>
#include <thread>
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
  enum class Feedback { Hover, Step, Edge };

  Panel(framefx::Shm* shm, const UiFonts& fonts, std::string exe_dir);
  ~Panel();

  // Called for controller haptics: entering a control, slider steps, slider ends.
  void set_feedback(std::function<void(Feedback)> f) { feedback_ = std::move(f); }

  // Builds the ImGui frame. Call between ImGui::NewFrame() and ImGui::Render().
  void draw();

  // Pushes pending changes to the layer and persists them. Call every tick.
  // Returns true if the panel should be redrawn (e.g. status changed).
  bool tick(double now_s);

  // Writes pending changes now (the window is closing).
  void save_now();

  // The window should close (after Uninstall).
  bool wants_quit() const { return quit_; }

  // For snapshots: pick a page to render.
  void set_page(int page) { page_ = page; }
  // Snapshots: show the window as it looks while processing (nothing is applied).
  void set_preview(bool on) {
    preview_ = on;
    if (on) state_.enabled = true;
  }
  static int page_count();

 private:
  struct PresetEntry {
    framefx::Preset preset;
    std::string path;
    bool user = false;
    bool game = false;  // built-in game preset (presets/game-*.json), shown in its own section
  };
  enum class PresetGroup { BuiltIn, Games, User };
  enum class Naming { Idle, SaveNew, Rename };

  // Pages.
  void draw_sidebar(float width, float height);
  void page_home();
  void page_detail();
  void page_color();
  void page_tone();
  void page_developers();
  void page_about();
  void preset_grid(PresetGroup group);
  void preset_actions();
  void naming_dialog();

  // Steam-style widgets. Each returns true when the value changed / was clicked.
  bool slider_row(const char* label, const char* desc, float* v, const framefx::Range& r, const char* fmt,
                  ImU32 fill);
  bool nav_item(const char* label, bool selected, float width);
  bool button(const char* label, bool primary, float width = 0, bool danger = false);
  bool switch_row(const char* label, const char* desc, bool on);
  bool preset_card(const PresetEntry& e, bool selected, float width, float height);
  void page_title(const char* title, const char* subtitle = nullptr);
  void section(const char* title);
  void note(const char* text, ImU32 colour = 0);
  void command_row(const char* cmd, const char* desc);
  void code_block(const std::string& text);
  void about_card(const char* name, const std::string& version_line);
  // Steam-style scrolling: press on empty space and drag; flicks coast.
  void drag_scroll();
  void toggle_switch(ImVec2 right_centre, bool on);
  // Bookkeeping after each interactive item: tracks the hovered control for haptics.
  bool interact(bool pressed);
  void feedback(Feedback f) {
    if (feedback_) feedback_(f);
  }

  // Presets.
  void reload_presets();
  void load_preset(const PresetEntry& e);
  bool current_is_user() const;
  bool modified() const;
  void save_new(const std::string& name);
  void save_changes();
  void rename_current(const std::string& name);
  void delete_current();
  void ask_name(Naming what, const std::string& initial);

  // Changes made through the API (framefx set ...) while the window is open.
  void reload_state_if_changed();
  long long state_mtime() const;
  void check_update();
  void start_update();
  void draw_update_progress();
  std::string update_progress_file() const;

  void mark_colour();
  void mark_params();
  void toast(const std::string& text, double seconds = 3.0);
  std::string status_line(bool* ok) const;

  framefx::Shm* shm_;
  UiFonts fonts_;
  std::string exe_dir_;
  bool quit_ = false;
  bool autostart_ = false;
  double autostart_tap_until_s_ = 0;
  double autostart_check_s_ = 0;
  std::thread autostart_thread_;
  bool autostart_busy_ = false;     // guarded by upd_mu_
  std::string autostart_error_;     // guarded by upd_mu_
  void set_autostart_async(bool on);
  int saved_page_ = -1;
  void save_ui();  // remembers the open page
  bool preview_ = false;
  framefx::StateApplier applier_;
  framefx::RuntimeState state_;
  framefx::Preset loaded_;  // the preset file's settings, to detect edits
  std::vector<PresetEntry> presets_;
  Naming naming_ = Naming::Idle;
  bool naming_open_ = false;  // the popup still has to be opened this frame
  char name_buf_[64] = {};
  int page_ = 0;

  std::function<void(Feedback)> feedback_;
  unsigned hovered_now_ = 0, hovered_last_ = 0;  // ImGuiID of the hovered control
  unsigned step_slider_ = 0;                     // slider being dragged
  int step_bucket_ = -1;                         // its last 1/40 step

  bool colour_dirty_ = true;
  bool params_dirty_ = true;
  bool save_pending_ = false;
  double last_change_s_ = 0;
  double last_apply_s_ = 0;
  double confirm_delete_until_s_ = 0;
  double confirm_uninstall_until_s_ = 0;
  long long state_mtime_ = 0;  // of current.json as last written / read here
  double last_state_check_s_ = 0;

  bool dragging_ = false;
  float scroll_vel_ = 0;

  // Update check (`framefx update`, on a thread: it talks to GitHub).
  struct UpdateInfo {
    enum class State { Idle, Checking, Done } state = State::Idle;
    bool ok = false, available = false;
    std::string latest, error;
  };
  std::mutex upd_mu_;
  UpdateInfo upd_;
  std::thread upd_thread_;
  bool upd_changed_ = false;
  std::string last_status_;
  std::string toast_;
  double toast_until_s_ = 0;
  bool updating_ = false;  // the updater runs: About shows its progress
  std::string update_progress_;
  double update_read_s_ = 0;
  double now_s_ = 0;
};
