// Custom shader format (docs/custom-shaders.md) and chain generation.
//
// A custom shader is a GLSL snippet with annotations in comments:
//
//   // @name        Виньетка
//   // @description Затемнение по краям каждого глаза
//   // @stage       post                      (pre = before the colour LUT)
//   // @param float strength "Сила" 0 1 0.3  (min max default)
//   // @param bool  invert   "Инвертировать" 0
//   vec3 fx_effect(vec3 color, FxContext ctx) { ... }
//
// All active shaders are spliced into shaders/framefx.frag as functions and
// run inside the one post-process pass, so each costs only its own ALU work.
#pragma once

#include <array>
#include <map>
#include <string>
#include <vector>

#include "framefx_shm.h"
#include "preset.h"

namespace framefx {

struct ShaderParam {
  enum class Type { Float, Bool };
  Type type = Type::Float;
  std::string id;
  std::string label;
  float min = 0, max = 1, def = 0;
};

struct UserShader {
  std::string file;  // file name inside the shaders directory
  std::string name;
  std::string description;
  bool pre_stage = false;
  std::vector<ShaderParam> params;
  std::string source;
};

// Parses annotations and checks the basic contract. On failure `err` says
// what to fix (in Russian, shown in the panel).
bool parse_user_shader(const std::string& file, const std::string& source, UserShader& out, std::string* err);

struct Chain {
  std::string glsl;  // full fragment shader; empty = no custom shader active
  std::array<float, kMaxUserParams> values{};  // packed parameter values
  std::vector<std::string> active;              // files, in execution order
  std::vector<std::string> warnings;            // skipped shaders and why
};

// Builds the fragment shader for the enabled entries of `states` (in order).
// `library` maps file name -> parsed shader. Entries that are missing, failed
// to parse, or overflow the parameter budget are skipped with a warning.
Chain build_chain(const std::vector<UserShaderState>& states, const std::map<std::string, UserShader>& library,
                  const std::string& fragment_template);

// Packs parameter values for an already-built chain (cheap; for slider moves).
std::array<float, kMaxUserParams> pack_values(const std::vector<UserShaderState>& states,
                                              const std::map<std::string, UserShader>& library);

// shaders/framefx.frag, embedded at build time.
const char* fragment_template();

}  // namespace framefx
