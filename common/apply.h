// Pushes a RuntimeState into the shared state (params + baked LUT).
#pragma once

#include <memory>
#include <string>

#include "color.h"
#include "framefx_shm.h"
#include "preset.h"

namespace framefx {

class StateApplier {
 public:
  // Writes params; re-bakes and writes the LUT when `colour_changed`.
  void apply(Shm* shm, const RuntimeState& s, bool colour_changed);

  // Last .cube load error, empty when fine.
  const std::string& lut_error() const { return lut_error_; }

 private:
  const CubeLut* cube_for(const RuntimeState& s);

  std::string cube_file_;
  std::unique_ptr<CubeLut> cube_;
  std::string lut_error_;
  std::unique_ptr<uint16_t[]> buf_;
};

// Reads ~/.local/share/framefx/user/current.json. Without it returns a disabled,
// neutral state so that a fresh install changes nothing on screen.
RuntimeState load_state_or_default();

// Shm initializer used by whichever process creates the shared state first.
void shm_init_from_saved_state(Shm* shm, void* unused);

}  // namespace framefx
