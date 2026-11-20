// The FrameFX settings panel (Dear ImGui) and its state handling.
#pragma once

#include <string>
#include <vector>

#include "apply.h"
#include "framefx_shm.h"
#include "preset.h"
#include "shader_manager.h"

class Panel {
 public:
  explicit Panel(framefx::Shm* shm);

  // Builds the ImGui frame. Call between ImGui::NewFrame() and ImGui::Render().
  void draw();

  // Pushes pending changes to the layer and persists them. Call every tick.
  // Returns true if the panel should be redrawn (e.g. status changed).
  bool tick(double now_s);

 private:
  struct PresetEntry {
    std::string label;
    std::string path;
    bool user = false;
  };

  void reload_lists();
  void load_preset(const PresetEntry& e);
  void save_user_preset();
  void draw_shaders();
  bool ensure_shader_entries();
  std::string status_line(bool* ok) const;

  framefx::Shm* shm_;
  framefx::StateApplier applier_;
  ShaderManager shaders_;
  bool chain_dirty_ = true;
  double last_scan_s_ = -10;
  framefx::RuntimeState state_;
  std::vector<PresetEntry> presets_;
  std::vector<std::string> luts_;
  int preset_idx_ = -1;

  bool colour_dirty_ = true;
  bool params_dirty_ = true;
  bool save_pending_ = false;
  double last_change_s_ = 0;
  double last_apply_s_ = 0;
  std::string last_status_;
  std::string toast_;
  double toast_until_s_ = 0;
  double now_s_ = 0;
};
