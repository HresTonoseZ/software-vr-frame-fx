// Custom shader pipeline tests: annotation parsing, chain generation and real
// glslang compilation of the template and of every example shader.

#include <cstdio>
#include <map>
#include <string>
#include <vector>

#include <dirent.h>

#include "shader_compiler.h"
#include "user_shader.h"

using namespace framefx;

static int g_failed = 0;
#define CHECK(cond)                                                \
  do {                                                             \
    if (!(cond)) {                                                 \
      std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); \
      ++g_failed;                                                  \
    }                                                              \
  } while (0)

static bool compiles(const std::string& src, std::string* log_out = nullptr) {
  std::vector<uint32_t> spv;
  std::string log;
  const bool ok = compile_fragment(src, spv, log);
  if (!ok && !log_out) std::printf("  glslang:\n%s\n", log.c_str());
  if (log_out) *log_out = log;
  return ok && spv.size() > 5 && spv[0] == 0x07230203u;
}

static void test_template_compiles() { CHECK(compiles(fragment_template())); }

static void test_parse_rules() {
  UserShader sh;
  std::string err;
  const std::string ok =
      "// @name Тест\n// @stage pre\n// @param float amount \"Сила\" 0 2 0.5\n// @param bool flip \"Флип\" 1\n"
      "vec3 fx_effect(vec3 color, FxContext ctx) { return flip ? color * amount : color; }\n";
  CHECK(parse_user_shader("t.glsl", ok, sh, &err));
  CHECK(sh.name == "Тест" && sh.pre_stage && sh.params.size() == 2);
  CHECK(sh.params[0].max == 2.0f && sh.params[0].def == 0.5f && sh.params[0].label == "Сила");
  CHECK(sh.params[1].type == ShaderParam::Type::Bool && sh.params[1].def == 1.0f);

  const char* bad[] = {
      "#version 450\nvec3 fx_effect(vec3 color, FxContext ctx) { return color; }\n",
      "vec3 effect(vec3 color) { return color; }\n",
      "// @param float size \"x\" 0 1 0\nvec3 fx_effect(vec3 color, FxContext ctx) { return color; }\n",
      "// @param float rgb \"x\" 0 1 0\nvec3 fx_effect(vec3 color, FxContext ctx) { return color; }\n",
      "// @param float fx_a \"x\" 0 1 0\nvec3 fx_effect(vec3 color, FxContext ctx) { return color; }\n",
      "// @param float a1 \"x\" 1 0 0\nvec3 fx_effect(vec3 color, FxContext ctx) { return color; }\n",
      "// @param int a1 \"x\" 0 1 0\nvec3 fx_effect(vec3 color, FxContext ctx) { return color; }\n",
      "// @param float k \"x\" 0 1 0\n// @param float k \"y\" 0 1 0\nvec3 fx_effect(vec3 color, FxContext ctx) { return color; }\n",
      "// @stage middle\nvec3 fx_effect(vec3 color, FxContext ctx) { return color; }\n",
  };
  for (const char* src : bad) {
    UserShader b;
    CHECK(!parse_user_shader("bad.glsl", src, b, &err));
  }
}

static std::map<std::string, UserShader> load_examples() {
  std::map<std::string, UserShader> lib;
  const std::string dir = FRAMEFX_EXAMPLES_DIR;
  DIR* d = opendir(dir.c_str());
  CHECK(d != nullptr);
  while (d) {
    dirent* e = readdir(d);
    if (!e) break;
    std::string n = e->d_name;
    if (n.size() < 6 || n.compare(n.size() - 5, 5, ".glsl") != 0) continue;
    std::string text, err;
    UserShader sh;
    CHECK(read_text_file(dir + "/" + n, text));
    const bool ok = parse_user_shader(n, text, sh, &err);
    if (!ok) std::printf("  %s\n", err.c_str());
    CHECK(ok);
    if (ok) lib[n] = sh;
  }
  if (d) closedir(d);
  return lib;
}

static void test_examples_compile(const std::map<std::string, UserShader>& lib) {
  CHECK(lib.size() >= 4);
  std::vector<UserShaderState> all;
  for (const auto& kv : lib) {
    UserShaderState st;
    st.file = kv.first;
    all.push_back(st);
    Chain one = build_chain({st}, lib, fragment_template());
    CHECK(one.active.size() == 1 && one.warnings.empty());
    std::printf("example %s: ", kv.first.c_str());
    const bool ok = compiles(one.glsl);
    std::printf("%s\n", ok ? "ok" : "FAILED");
    CHECK(ok);
  }
  // Everything at once: names must not collide across shaders.
  Chain chain = build_chain(all, lib, fragment_template());
  CHECK(chain.active.size() == lib.size());
  CHECK(compiles(chain.glsl));

  // Parameter packing follows chain order and defaults.
  const auto values = pack_values(all, lib);
  size_t k = 0;
  for (const auto& kv : lib)
    for (const ShaderParam& p : kv.second.params) CHECK(values[k++] == p.def);
  for (size_t i = 0; i < kMaxUserParams; ++i) CHECK(chain.values[i] == values[i]);
}

static void test_chain_behaviour() {
  std::map<std::string, UserShader> lib;
  UserShader a;
  std::string err;
  CHECK(parse_user_shader("a.glsl",
                          "// @param float gain \"g\" 0 4 2\n"
                          "vec3 fx_effect(vec3 color, FxContext ctx) { return color * gain; }\n",
                          a, &err));
  lib["a.glsl"] = a;

  UserShaderState st;
  st.file = "a.glsl";
  st.params["gain"] = 10.0f;  // clamped to max
  Chain c = build_chain({st}, lib, fragment_template());
  CHECK(c.values[0] == 4.0f);

  st.enabled = false;
  CHECK(build_chain({st}, lib, fragment_template()).glsl.empty());  // nothing active -> built-in

  UserShaderState missing;
  missing.file = "nope.glsl";
  Chain m = build_chain({missing}, lib, fragment_template());
  CHECK(m.glsl.empty() && m.warnings.size() == 1);

  // Compile errors point at the user's file and line.
  UserShader broken;
  CHECK(parse_user_shader("broken.glsl",
                          "vec3 fx_effect(vec3 color, FxContext ctx) {\n  return colr;\n}\n", broken, &err));
  std::map<std::string, UserShader> blib{{"broken.glsl", broken}};
  UserShaderState bs;
  bs.file = "broken.glsl";
  std::string log;
  CHECK(!compiles(build_chain({bs}, blib, fragment_template()).glsl, &log));
  std::printf("expected error: %s", log.c_str());
  CHECK(log.find("broken.glsl") != std::string::npos);
  CHECK(log.find(":2") != std::string::npos);
}

int main() {
  test_template_compiles();
  test_parse_rules();
  test_examples_compile(load_examples());
  test_chain_behaviour();
  if (g_failed) {
    std::printf("%d check(s) failed\n", g_failed);
    return 1;
  }
  std::printf("all shader tests passed\n");
  return 0;
}
