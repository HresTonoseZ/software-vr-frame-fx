#include "user_shader.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <locale>
#include <set>
#include <sstream>

#include "framefx_frag_template.h"

namespace framefx {

const char* fragment_template() { return kFramefxFragTemplate; }

namespace {

const char* const kUserCodeMarker = "//@@FX_USER_CODE@@";
const char* const kPreCallsMarker = "//@@FX_PRE_CALLS@@";
const char* const kPostCallsMarker = "//@@FX_POST_CALLS@@";

std::string trim(const std::string& s) {
  const size_t a = s.find_first_not_of(" \t\r");
  if (a == std::string::npos) return "";
  const size_t b = s.find_last_not_of(" \t\r");
  return s.substr(a, b - a + 1);
}

bool is_identifier(const std::string& s) {
  if (s.empty() || !(std::isalpha(static_cast<unsigned char>(s[0])) || s[0] == '_')) return false;
  for (char c : s)
    if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '_')) return false;
  return true;
}

// Names a parameter macro must not shadow: GLSL keywords, common built-ins
// and everything the template provides.
bool is_reserved(const std::string& id) {
  static const std::set<std::string> kReserved = {
      "float", "int", "uint", "bool", "double", "void", "true", "false", "struct", "const", "uniform",
      "in", "out", "inout", "return", "if", "else", "for", "while", "do", "break", "continue", "discard",
      "switch", "case", "default", "vec2", "vec3", "vec4", "ivec2", "ivec3", "ivec4", "uvec2", "uvec3",
      "uvec4", "bvec2", "bvec3", "bvec4", "mat2", "mat3", "mat4", "sampler2D", "sampler3D", "texture",
      "texelFetch", "mix", "clamp", "min", "max", "abs", "pow", "exp", "exp2", "log", "log2", "sqrt",
      "inversesqrt", "sin", "cos", "tan", "asin", "acos", "atan", "floor", "ceil", "fract", "mod", "step",
      "smoothstep", "length", "distance", "dot", "cross", "normalize", "sign", "main", "color", "ctx",
      "c", "pc", "srcTex", "lutTex", "outColor", "luma", "hash", "fetch", "centerMask", "srgbEncode",
      "srgbDecode", "SRC_LINEAR", "DST_LINEAR", "LUT_SIZE",
      // FxContext and FxUser members: a macro with these names would break ctx.size, fx_u.p, ...
      "pixel", "size", "uv", "eye_uv", "eye", "time", "frame", "header"};
  if (kReserved.count(id)) return true;
  if (id.rfind("fx_", 0) == 0 || id.rfind("gl_", 0) == 0 || id.rfind("FX_", 0) == 0) return true;
  // Anything that reads as a swizzle (x, rgb, st, ...) would break color.rgb.
  if (id.size() <= 4)
    for (const char* set : {"xyzw", "rgba", "stpq"})
      if (id.find_first_not_of(set) == std::string::npos) return true;
  return false;
}

bool parse_float(std::istringstream& in, float& v) {
  std::string tok;
  if (!(in >> tok)) return false;
  std::istringstream t(tok);
  t.imbue(std::locale::classic());
  return static_cast<bool>(t >> v) && t.peek() == std::char_traits<char>::eof();
}

std::string param_ref(int k) {
  static const char* comp[4] = {"x", "y", "z", "w"};
  return "fx_u.p[" + std::to_string(k / 4) + "]." + comp[k % 4];
}

std::string replace_once(std::string s, const std::string& marker, const std::string& with) {
  const size_t pos = s.find(marker);
  if (pos != std::string::npos) s.replace(pos, marker.size(), with);
  return s;
}

float value_for(const ShaderParam& p, const UserShaderState& st) {
  auto it = st.params.find(p.id);
  float v = it == st.params.end() ? p.def : it->second;
  if (p.type == ShaderParam::Type::Bool) return v > 0.5f ? 1.0f : 0.0f;
  return std::min(p.max, std::max(p.min, v));
}

// Escapes a file name for a #line "..." directive.
std::string quoted(const std::string& s) {
  std::string out = "\"";
  for (char c : s) out += (c == '"' || c == '\\') ? '_' : c;
  return out + "\"";
}

}  // namespace

bool parse_user_shader(const std::string& file, const std::string& source, UserShader& out, std::string* err) {
  auto fail = [&](const std::string& msg) {
    if (err) *err = file + ": " + msg;
    return false;
  };

  UserShader sh;
  sh.file = file;
  sh.name = file;
  sh.source = source;
  std::set<std::string> ids;

  std::istringstream in(source);
  std::string line;
  int line_no = 0;
  while (std::getline(in, line)) {
    ++line_no;
    const std::string t = trim(line);
    if (t.rfind("#version", 0) == 0) return fail("строка " + std::to_string(line_no) + ": уберите #version, его добавляет FrameFX");
    if (t.rfind("//", 0) != 0) continue;
    const std::string body = trim(t.substr(2));
    if (body.empty() || body[0] != '@') continue;

    std::istringstream ls(body);
    std::string tag;
    ls >> tag;
    std::string rest;
    std::getline(ls, rest);
    rest = trim(rest);
    const std::string where = "строка " + std::to_string(line_no) + ": ";

    if (tag == "@name") {
      if (!rest.empty()) sh.name = rest;
    } else if (tag == "@description") {
      sh.description = rest;
    } else if (tag == "@stage") {
      if (rest == "pre")
        sh.pre_stage = true;
      else if (rest == "post")
        sh.pre_stage = false;
      else
        return fail(where + "@stage должен быть pre или post");
    } else if (tag == "@param") {
      std::istringstream ps(rest);
      ps.imbue(std::locale::classic());
      ShaderParam p;
      std::string type;
      ps >> type >> p.id;
      if (type == "float")
        p.type = ShaderParam::Type::Float;
      else if (type == "bool")
        p.type = ShaderParam::Type::Bool;
      else
        return fail(where + "тип параметра должен быть float или bool");
      if (!is_identifier(p.id)) return fail(where + "имя параметра '" + p.id + "' не подходит для GLSL");
      if (is_reserved(p.id)) return fail(where + "имя параметра '" + p.id + "' зарезервировано, выберите другое");
      if (!ids.insert(p.id).second) return fail(where + "параметр '" + p.id + "' объявлен дважды");

      // Optional "label in quotes".
      ps >> std::ws;
      if (ps.peek() == '"') {
        ps.get();
        std::getline(ps, p.label, '"');
      }
      if (p.label.empty()) p.label = p.id;

      if (p.type == ShaderParam::Type::Float) {
        if (!parse_float(ps, p.min) || !parse_float(ps, p.max) || !parse_float(ps, p.def))
          return fail(where + "нужно: @param float имя \"подпись\" мин макс по_умолчанию");
        if (!(p.max > p.min)) return fail(where + "макс должен быть больше мин");
        p.def = std::min(p.max, std::max(p.min, p.def));
      } else {
        p.min = 0;
        p.max = 1;
        float d = 0;
        if (!parse_float(ps, d)) return fail(where + "нужно: @param bool имя \"подпись\" 0|1");
        p.def = d > 0.5f ? 1.0f : 0.0f;
      }
      sh.params.push_back(std::move(p));
    }
    // Unknown @tags are ignored so newer shaders still load.
  }

  if (source.find("fx_effect") == std::string::npos)
    return fail("нет функции vec3 fx_effect(vec3 color, FxContext ctx)");
  if (int(sh.params.size()) > kMaxUserParams)
    return fail("слишком много параметров (максимум " + std::to_string(kMaxUserParams) + ")");
  out = std::move(sh);
  return true;
}

Chain build_chain(const std::vector<UserShaderState>& states, const std::map<std::string, UserShader>& library,
                  const std::string& fragment_template) {
  Chain chain;
  std::string code, pre_calls, post_calls;
  int next_param = 0;
  int index = 0;

  for (const UserShaderState& st : states) {
    if (!st.enabled) continue;
    auto it = library.find(st.file);
    if (it == library.end()) {
      chain.warnings.push_back(st.file + ": файл не найден или содержит ошибку");
      continue;
    }
    const UserShader& sh = it->second;
    if (next_param + int(sh.params.size()) > kMaxUserParams) {
      chain.warnings.push_back(st.file + ": не хватило места для параметров (всего " +
                               std::to_string(kMaxUserParams) + " на цепочку)");
      continue;
    }

    const std::string fn = "fx_effect_" + std::to_string(index);
    code += "\n// ---- " + sh.file + "\n";
    code += "#define fx_effect " + fn + "\n";
    for (size_t i = 0; i < sh.params.size(); ++i) {
      const ShaderParam& p = sh.params[i];
      const std::string ref = param_ref(next_param + int(i));
      code += "#define " + p.id + " " +
              (p.type == ShaderParam::Type::Bool ? "(" + ref + " > 0.5)" : "(" + ref + ")") + "\n";
      chain.values[size_t(next_param) + i] = value_for(p, st);
    }
    code += "#line 1 " + quoted(sh.file) + "\n";
    code += sh.source;
    if (sh.source.empty() || sh.source.back() != '\n') code += "\n";
    code += "#line 1 \"framefx-chain\"\n";
    code += "#undef fx_effect\n";
    for (const ShaderParam& p : sh.params) code += "#undef " + p.id + "\n";

    (sh.pre_stage ? pre_calls : post_calls) += "  c = " + fn + "(c, ctx);\n";
    next_param += int(sh.params.size());
    chain.active.push_back(sh.file);
    ++index;
  }

  if (chain.active.empty()) return chain;  // glsl stays empty: built-in shader

  std::string src = replace_once(fragment_template, kUserCodeMarker, code);
  src = replace_once(src, kPreCallsMarker, pre_calls);
  src = replace_once(src, kPostCallsMarker, post_calls);
  chain.glsl = std::move(src);
  return chain;
}

std::array<float, kMaxUserParams> pack_values(const std::vector<UserShaderState>& states,
                                              const std::map<std::string, UserShader>& library) {
  std::array<float, kMaxUserParams> values{};
  int next = 0;
  for (const UserShaderState& st : states) {
    if (!st.enabled) continue;
    auto it = library.find(st.file);
    if (it == library.end()) continue;
    const UserShader& sh = it->second;
    if (next + int(sh.params.size()) > kMaxUserParams) continue;
    for (const ShaderParam& p : sh.params) values[size_t(next++)] = value_for(p, st);
  }
  return values;
}

}  // namespace framefx
