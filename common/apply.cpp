#include "apply.h"

namespace framefx {

void StateApplier::apply(Shm* shm, const RuntimeState& s, bool colour_changed) {
  if (!shm) return;
  if (colour_changed) {
    if (!buf_) buf_.reset(new uint16_t[kLutTexels * 4]);
    bake_lut(s.preset, buf_.get());
    lut_write(shm, buf_.get());
  }
  seq_write(shm->params, make_params(s));
}

RuntimeState load_state_or_default() {
  RuntimeState s;
  std::string text;
  if (read_text_file(state_file(), text) && state_from_json(text, s, nullptr)) return s;
  RuntimeState neutral;
  neutral.enabled = false;
  neutral.preset.name = "Neutral";
  return neutral;
}

void shm_init_from_saved_state(Shm* shm, void*) {
  StateApplier a;
  a.apply(shm, load_state_or_default(), true);
}

}  // namespace framefx
