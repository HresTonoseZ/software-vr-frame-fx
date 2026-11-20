#include "apply.h"

#include <algorithm>

namespace framefx {

const CubeLut* StateApplier::cube_for(const RuntimeState& s) {
  if (!s.preset.lut || s.preset.lut->file.empty() || s.preset.lut->mix <= 0.0f) return nullptr;
  const std::string& file = s.preset.lut->file;
  if (file.find("..") != std::string::npos) {
    lut_error_ = "LUT path must stay inside the luts directory";
    return nullptr;
  }
  if (cube_ && cube_file_ == file) return cube_.get();
  cube_.reset();
  cube_file_ = file;
  std::string text, err;
  if (!read_text_file(luts_dir() + "/" + file, text)) {
    lut_error_ = "cannot read " + file;
    return nullptr;
  }
  auto lut = std::make_unique<CubeLut>();
  if (!parse_cube(text, *lut, &err)) {
    lut_error_ = file + ": " + err;
    return nullptr;
  }
  lut_error_.clear();
  cube_ = std::move(lut);
  return cube_.get();
}

void StateApplier::apply(Shm* shm, const RuntimeState& s, bool colour_changed) {
  if (!shm) return;
  if (colour_changed) {
    if (!buf_) buf_.reset(new uint16_t[kLutTexels * 4]);
    if (!s.preset.lut) lut_error_.clear();
    bake_lut(s.preset, cube_for(s), buf_.get());
    lut_write(shm, buf_.get());
  }
  Params p = make_params(s);
  std::copy(user_.begin(), user_.end(), p.user);
  seq_write(shm->params, p);
}

RuntimeState load_state_or_default() {
  RuntimeState s;
  std::string text;
  if (read_text_file(state_file(), text) && state_from_json(text, s, nullptr)) return s;
  RuntimeState neutral;
  neutral.enabled = false;
  neutral.preset.name = "Нейтральный";
  return neutral;
}

void shm_init_from_saved_state(Shm* shm, void*) {
  StateApplier a;
  a.apply(shm, load_state_or_default(), true);
}

}  // namespace framefx
