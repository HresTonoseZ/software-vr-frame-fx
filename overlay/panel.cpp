#include "panel.h"

#include <algorithm>
#include <cfloat>
#include <cstdio>
#include <cstring>

#include <dirent.h>
#include <unistd.h>

#include "imgui.h"

namespace fxp = framefx;

namespace {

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

bool slider(const char* label, float* v, float lo, float hi, const char* fmt = "%.2f") {
  return ImGui::SliderFloat(label, v, lo, hi, fmt, ImGuiSliderFlags_AlwaysClamp);
}

bool slider3(const char* label, std::array<float, 3>& v, float lo, float hi) {
  return ImGui::SliderFloat3(label, v.data(), lo, hi, "%.3f", ImGuiSliderFlags_AlwaysClamp);
}

}  // namespace

Panel::Panel(fxp::Shm* shm) : shm_(shm), shaders_(shm) {
  state_ = fxp::load_state_or_default();
  reload_lists();
  for (size_t i = 0; i < presets_.size(); ++i)
    if (presets_[i].path == state_.preset_file) preset_idx_ = int(i);
}

void Panel::reload_lists() {
  presets_.clear();
  const std::string builtin = fxp::data_dir() + "/presets";
  const std::string user = fxp::user_presets_dir();
  for (int pass = 0; pass < 2; ++pass) {
    const std::string& dir = pass == 0 ? builtin : user;
    std::vector<std::string> files = list_files(dir, ".json");
    // Neutral first among the built-ins.
    std::stable_partition(files.begin(), files.end(), [](const std::string& f) { return f == "neutral.json"; });
    for (const std::string& f : files) {
      std::string text;
      fxp::Preset p;
      if (!fxp::read_text_file(dir + "/" + f, text) || !fxp::preset_from_json(text, p, nullptr)) continue;
      presets_.push_back({p.name, dir + "/" + f, pass == 1});
    }
  }
  luts_ = list_files(fxp::luts_dir(), ".cube");
}

void Panel::load_preset(const PresetEntry& e) {
  std::string text, err;
  fxp::Preset p;
  if (!fxp::read_text_file(e.path, text) || !fxp::preset_from_json(text, p, &err)) {
    toast_ = "Не удалось загрузить пресет: " + err;
    toast_until_s_ = now_s_ + 4;
    return;
  }
  // Presets without a "shaders" list leave the custom shader setup alone.
  if (!p.shaders_specified) p.shaders = state_.preset.shaders;
  state_.preset = p;
  state_.preset_file = e.path;
  ensure_shader_entries();
  colour_dirty_ = params_dirty_ = save_pending_ = chain_dirty_ = true;
  last_change_s_ = now_s_;
}

// Every shader file in the folder gets a (disabled) row so it can be switched on.
bool Panel::ensure_shader_entries() {
  auto& list = state_.preset.shaders;
  bool changed = false;
  auto add = [&](const std::string& file) {
    for (const fxp::UserShaderState& s : list)
      if (s.file == file) return;
    fxp::UserShaderState s;
    s.file = file;
    s.enabled = false;
    list.push_back(std::move(s));
    changed = true;
  };
  for (const auto& kv : shaders_.library()) add(kv.first);
  for (const auto& kv : shaders_.parse_errors()) add(kv.first);
  return changed;
}

void Panel::draw_shaders() {
  ImGui::SeparatorText("Свои шейдеры");
  ImGui::TextDisabled("Папка: %s  ·  изменения подхватываются сами", fxp::shaders_dir().c_str());

  auto& list = state_.preset.shaders;
  const auto& lib = shaders_.library();
  const auto& errors = shaders_.parse_errors();
  bool chain = false, values = false;
  int move_from = -1, move_to = -1, remove = -1;

  for (int i = 0; i < int(list.size()); ++i) {
    fxp::UserShaderState& st = list[size_t(i)];
    ImGui::PushID(i);
    if (ImGui::Checkbox("##on", &st.enabled)) chain = true;
    ImGui::SameLine();
    if (ImGui::ArrowButton("##up", ImGuiDir_Up) && i > 0) {
      move_from = i;
      move_to = i - 1;
    }
    ImGui::SameLine();
    if (ImGui::ArrowButton("##down", ImGuiDir_Down) && i + 1 < int(list.size())) {
      move_from = i;
      move_to = i + 1;
    }
    ImGui::SameLine();

    auto it = lib.find(st.file);
    if (it != lib.end()) {
      const fxp::UserShader& sh = it->second;
      ImGui::Text("%s   (%s, %s)", sh.name.c_str(), sh.file.c_str(), sh.pre_stage ? "до LUT" : "после LUT");
      if (!sh.description.empty() && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", sh.description.c_str());
      if (st.enabled && !sh.params.empty()) {
        ImGui::Indent();
        ImGui::PushItemWidth(-260);
        for (const fxp::ShaderParam& p : sh.params) {
          auto pv = st.params.find(p.id);
          float v = pv == st.params.end() ? p.def : pv->second;
          if (p.type == fxp::ShaderParam::Type::Bool) {
            bool b = v > 0.5f;
            if (ImGui::Checkbox(p.label.c_str(), &b)) {
              st.params[p.id] = b ? 1.0f : 0.0f;
              values = true;
            }
          } else if (ImGui::SliderFloat(p.label.c_str(), &v, p.min, p.max, "%.3f", ImGuiSliderFlags_AlwaysClamp)) {
            st.params[p.id] = v;
            values = true;
          }
        }
        ImGui::PopItemWidth();
        ImGui::Unindent();
      }
    } else {
      auto e = errors.find(st.file);
      ImGui::TextColored(ImVec4(0.95f, 0.5f, 0.4f, 1), "%s", e != errors.end() ? e->second.c_str()
                                                                              : (st.file + ": файл не найден").c_str());
      ImGui::SameLine();
      if (ImGui::SmallButton("Убрать")) remove = i;
    }
    ImGui::PopID();
  }

  if (move_from >= 0) {
    std::swap(list[size_t(move_from)], list[size_t(move_to)]);
    chain = true;
  }
  if (remove >= 0) {
    list.erase(list.begin() + remove);
    chain = true;
  }
  if (list.empty())
    ImGui::TextDisabled("Положите сюда .glsl файлы. Как их писать: docs/custom-shaders.md");
  if (!shaders_.compile_error().empty()) {
    ImGui::TextColored(ImVec4(0.95f, 0.5f, 0.4f, 1), "Ошибка компиляции (работает прошлая рабочая версия):");
    ImGui::TextWrapped("%s", shaders_.compile_error().c_str());
  }
  for (const std::string& w : shaders_.warnings()) ImGui::TextColored(ImVec4(0.95f, 0.7f, 0.35f, 1), "%s", w.c_str());

  if (chain) chain_dirty_ = true;
  if (values) params_dirty_ = true;
  if (chain || values) {
    save_pending_ = true;
    last_change_s_ = now_s_;
  }
}

void Panel::save_user_preset() {
  const std::string dir = fxp::user_presets_dir();
  if (!fxp::make_dirs(dir)) {
    toast_ = "Не удалось создать " + dir;
    toast_until_s_ = now_s_ + 4;
    return;
  }
  for (int n = 1; n < 1000; ++n) {
    const std::string path = dir + "/custom-" + std::to_string(n) + ".json";
    if (access(path.c_str(), F_OK) == 0) continue;
    fxp::Preset p = state_.preset;
    p.name = "Свой " + std::to_string(n);
    p.description = "Сохранено из панели FrameFX";
    if (!fxp::write_text_file_atomic(path, fxp::preset_to_json(p))) break;
    state_.preset.name = p.name;
    state_.preset_file = path;
    reload_lists();
    for (size_t i = 0; i < presets_.size(); ++i)
      if (presets_[i].path == path) preset_idx_ = int(i);
    save_pending_ = true;
    toast_ = "Сохранено: " + p.name;
    toast_until_s_ = now_s_ + 3;
    return;
  }
  toast_ = "Не удалось сохранить пресет";
  toast_until_s_ = now_s_ + 4;
}

std::string Panel::status_line(bool* ok) const {
  *ok = false;
  fxp::Stats st;
  if (!shm_ || !fxp::seq_read(shm_->stats, st) || st.status == fxp::kLayerNotSeen)
    return "Слой не найден: SteamVR ещё не запускался с FrameFX";
  const double age_s = double(fxp::monotonic_ns() - st.update_ns) / 1e9;
  if (st.status == fxp::kLayerPassthrough)
    return "Слой выключен (файл disable или защита от падений, см. layer.log)";
  if (st.status == fxp::kLayerError) return "Ошибка слоя, см. ~/.local/state/framefx/layer.log";
  if (age_s > 1.5) return "Слой не активен: компоновщик не выводит кадры";
  *ok = true;
  const char* shader = st.shader_status == fxp::kShaderCustom     ? "  ·  свои шейдеры работают"
                       : st.shader_status == fxp::kShaderRejected ? "  ·  свои шейдеры отклонены слоем"
                                                                  : "";
  char buf[200];
  std::snprintf(buf, sizeof(buf), "Слой активен  ·  GPU %.2f ms/кадр  ·  %ux%u%s", st.gpu_ms, st.width, st.height,
                shader);
  return buf;
}

void Panel::draw() {
  ImGuiIO& io = ImGui::GetIO();
  ImGui::SetNextWindowPos(ImVec2(0, 0));
  ImGui::SetNextWindowSize(io.DisplaySize);
  ImGui::Begin("FrameFX", nullptr,
               ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse |
                   ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);

  bool ok = false;
  const std::string status = status_line(&ok);
  ImGui::TextUnformatted("FrameFX");
  ImGui::SameLine();
  ImGui::TextColored(ok ? ImVec4(0.45f, 0.85f, 0.55f, 1) : ImVec4(0.95f, 0.7f, 0.35f, 1), "%s", status.c_str());

  if (ImGui::Checkbox("Включено", &state_.enabled)) params_dirty_ = save_pending_ = true;
  ImGui::SameLine();
  ImGui::SetNextItemWidth(360);
  const char* current = preset_idx_ >= 0 ? presets_[size_t(preset_idx_)].label.c_str() : state_.preset.name.c_str();
  if (ImGui::BeginCombo("##preset", current)) {
    for (size_t i = 0; i < presets_.size(); ++i) {
      std::string label = presets_[i].label + (presets_[i].user ? "  (свой)" : "");
      if (ImGui::Selectable(label.c_str(), int(i) == preset_idx_)) {
        preset_idx_ = int(i);
        load_preset(presets_[i]);
      }
    }
    ImGui::EndCombo();
  }
  ImGui::SameLine();
  if (ImGui::Checkbox("A/B: правый глаз без обработки", &state_.bypass_right)) params_dirty_ = save_pending_ = true;
  ImGui::SameLine();
  if (ImGui::Button("Сохранить как свой")) save_user_preset();
  ImGui::SameLine();
  if (ImGui::Button("Сбросить")) {
    std::vector<fxp::UserShaderState> shaders = state_.preset.shaders;
    for (fxp::UserShaderState& s : shaders) s.enabled = false;  // keep the list, switch everything off
    state_.preset = fxp::Preset{};
    state_.preset.name = "Нейтральный";
    state_.preset.shaders = std::move(shaders);
    state_.preset_file.clear();
    preset_idx_ = -1;
    colour_dirty_ = params_dirty_ = save_pending_ = chain_dirty_ = true;
  }
  ImGui::Separator();

  bool colour = false, params = false;
  fxp::Preset& p = state_.preset;
  if (ImGui::BeginTable("cols", 2, ImGuiTableFlags_SizingStretchSame)) {
    ImGui::TableNextColumn();
    ImGui::PushItemWidth(-260);
    ImGui::SeparatorText("Резкость (CAS)");
    params |= slider("Сила", &p.sharpen.strength, 0, 1);
    params |= slider("Только центр", &p.sharpen.center_weight, 0, 1);
    params |= slider("Анти-ореол", &p.sharpen.anti_halo, 0, 1);

    ImGui::SeparatorText("Уровни");
    colour |= slider("Точка чёрного", &p.levels.black, 0, 0.2f, "%.3f");
    colour |= slider("Точка белого", &p.levels.white, 0.8f, 1, "%.3f");
    colour |= slider("Гамма", &p.levels.gamma, 0.5f, 2);

    ImGui::SeparatorText("Дебандинг и дизеринг");
    params |= slider("Дебандинг", &p.deband.strength, 0, 1);
    params |= slider("Дизеринг", &p.deband.dither, 0, 1);
    ImGui::PopItemWidth();

    ImGui::TableNextColumn();
    ImGui::PushItemWidth(-260);
    ImGui::SeparatorText("Цвет");
    colour |= slider("Экспозиция, EV", &p.color.exposure, -2, 2);
    colour |= slider("Контраст", &p.color.contrast, -1, 1);
    colour |= slider("Насыщенность", &p.color.saturation, -1, 1);
    colour |= slider("Вибранс", &p.color.vibrance, -1, 1);
    colour |= slider("Температура", &p.color.temperature, -1, 1);
    colour |= slider("Оттенок", &p.color.tint, -1, 1);
    colour |= slider("Фильтр синего", &p.color.blue_filter, 0, 1);

    ImGui::SeparatorText("Тени / середина / света (R G B)");
    colour |= slider3("Lift", p.tone.lift, -0.25f, 0.25f);
    colour |= slider3("Gamma", p.tone.gamma, 0.5f, 2);
    colour |= slider3("Gain", p.tone.gain, 0.5f, 2);

    ImGui::SeparatorText("3D LUT (.cube)");
    const char* lut_label = p.lut ? p.lut->file.c_str() : "Нет";
    if (ImGui::BeginCombo("Файл", lut_label)) {
      if (ImGui::Selectable("Нет", !p.lut)) {
        p.lut.reset();
        colour = true;
      }
      for (const std::string& f : luts_)
        if (ImGui::Selectable(f.c_str(), p.lut && p.lut->file == f)) {
          p.lut = fxp::LutRef{f, p.lut ? p.lut->mix : 1.0f};
          colour = true;
        }
      ImGui::EndCombo();
    }
    if (p.lut) colour |= slider("Смешивание", &p.lut->mix, 0, 1);
    if (!applier_.lut_error().empty()) ImGui::TextColored(ImVec4(0.95f, 0.5f, 0.4f, 1), "%s", applier_.lut_error().c_str());
    if (ImGui::SmallButton("Обновить список")) reload_lists();
    ImGui::PopItemWidth();
    ImGui::EndTable();
  }

  draw_shaders();

  if (colour || params) {
    colour_dirty_ |= colour;
    params_dirty_ |= params;
    save_pending_ = true;
    last_change_s_ = now_s_;
  }

  if (!toast_.empty() && now_s_ < toast_until_s_) {
    ImGui::Separator();
    ImGui::TextUnformatted(toast_.c_str());
  }
  ImGui::End();
}

bool Panel::tick(double now_s) {
  now_s_ = now_s;
  bool redraw = false;

  // Custom shaders: watch the folder (hot reload) and rebuild the chain.
  if (now_s - last_scan_s_ >= 1.0) {
    last_scan_s_ = now_s;
    if (shaders_.rescan()) {
      if (ensure_shader_entries()) save_pending_ = true;
      chain_dirty_ = redraw = true;
    }
  }
  if (chain_dirty_) {
    shaders_.sync(state_.preset.shaders);
    chain_dirty_ = false;
    params_dirty_ = redraw = true;  // parameter slots may have moved
  }
  if (params_dirty_ || colour_dirty_) applier_.set_user_params(shaders_.values(state_.preset.shaders));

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
