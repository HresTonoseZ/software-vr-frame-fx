// Unit tests for the shared core: presets, colour pipeline, LUT, half floats,
// shared-memory seqlock. No GPU or SteamVR needed.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include <dirent.h>
#include <unistd.h>

#include "apply.h"
#include "color.h"
#include "framefx_shm.h"
#include "preset.h"

using namespace framefx;

static int g_failed = 0;
#define CHECK(cond)                                                \
  do {                                                             \
    if (!(cond)) {                                                 \
      std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); \
      ++g_failed;                                                  \
    }                                                              \
  } while (0)

static void test_half() {
  const float vals[] = {0.0f, 1.0f, 0.5f, 0.25f, 0.1f, 0.333f, 1e-5f, 65504.0f, -2.0f};
  for (float v : vals) {
    const float back = half_to_float(float_to_half(v));
    CHECK(std::fabs(back - v) <= std::fabs(v) * 1e-3f + 1e-7f);
  }
  CHECK(float_to_half(1.0f) == 0x3c00);
  CHECK(float_to_half(0.5f) == 0x3800);
}

static void test_srgb_roundtrip() {
  for (int i = 0; i <= 255; ++i) {
    const float v = i / 255.0f;
    CHECK(std::fabs(srgb_encode(srgb_decode(v)) - v) < 1e-5f);
  }
}

static void test_neutral_is_identity() {
  Preset p;
  float worst = 0;
  for (int r = 0; r <= 16; ++r)
    for (int g = 0; g <= 16; ++g)
      for (int b = 0; b <= 16; ++b) {
        const Rgb in{r / 16.0f, g / 16.0f, b / 16.0f};
        const Rgb out = grade(p, nullptr, in);
        for (int k = 0; k < 3; ++k) worst = std::max(worst, std::fabs(out[k] - in[k]));
      }
  std::printf("neutral max error %.2e\n", worst);
  CHECK(worst < 1e-4f);

  std::vector<uint16_t> lut(kLutTexels * 4);
  bake_lut(p, nullptr, lut.data());
  // Texel (r=32, g=0, b=0) must be red = 1.
  CHECK(std::fabs(half_to_float(lut[32 * 4 + 0]) - 1.0f) < 1e-3f);
  CHECK(std::fabs(half_to_float(lut[32 * 4 + 1])) < 1e-3f);
  CHECK(half_to_float(lut[3]) == 1.0f);  // alpha
}

static void test_controls_move_in_the_right_direction() {
  const Rgb grey{0.5f, 0.5f, 0.5f};
  const Rgb orange{0.8f, 0.5f, 0.3f};
  auto luma = [](const Rgb& c) { return 0.2126f * c[0] + 0.7152f * c[1] + 0.0722f * c[2]; };

  Preset p;
  p.color.exposure = 1.0f;
  CHECK(grade(p, nullptr, grey)[1] > 0.6f);

  p = Preset{};
  p.levels.gamma = 1.3f;
  CHECK(grade(p, nullptr, grey)[1] > 0.5f);

  p = Preset{};
  p.levels.black = 0.1f;
  CHECK(grade(p, nullptr, Rgb{0.05f, 0.05f, 0.05f})[0] == 0.0f);

  p = Preset{};
  p.color.saturation = -1.0f;
  const Rgb mono = grade(p, nullptr, orange);
  CHECK(std::fabs(mono[0] - mono[1]) < 1e-3f && std::fabs(mono[1] - mono[2]) < 1e-3f);

  p = Preset{};
  p.color.temperature = 1.0f;
  const Rgb warm = grade(p, nullptr, grey);
  CHECK(warm[0] > warm[2]);

  p = Preset{};
  p.color.blue_filter = 1.0f;
  CHECK(grade(p, nullptr, grey)[2] < 0.5f);

  p = Preset{};
  p.color.contrast = 0.5f;
  CHECK(luma(grade(p, nullptr, Rgb{0.8f, 0.8f, 0.8f})) > 0.8f);
  CHECK(luma(grade(p, nullptr, Rgb{0.2f, 0.2f, 0.2f})) < 0.2f);
}

static void test_cube() {
  // 2x2x2 LUT that inverts colours.
  const std::string text =
      "# test\nTITLE \"inv\"\nLUT_3D_SIZE 2\n"
      "1 1 1\n0 1 1\n1 0 1\n0 0 1\n1 1 0\n0 1 0\n1 0 0\n0 0 0\n";
  CubeLut lut;
  std::string err;
  CHECK(parse_cube(text, lut, &err));
  const Rgb s = lut.sample({0.25f, 0.5f, 1.0f});
  CHECK(std::fabs(s[0] - 0.75f) < 1e-5f && std::fabs(s[1] - 0.5f) < 1e-5f && std::fabs(s[2]) < 1e-5f);

  Preset p;
  p.lut = LutRef{"inv.cube", 1.0f};
  const Rgb g = grade(p, &lut, {0.2f, 0.4f, 0.6f});
  CHECK(std::fabs(g[0] - 0.8f) < 1e-4f);

  CubeLut bad;
  CHECK(!parse_cube("LUT_3D_SIZE 2\n1 1 1\n", bad, &err));
  CHECK(!parse_cube("LUT_1D_SIZE 16\n", bad, &err));
}

static void test_presets_load_and_roundtrip() {
  const std::string dir = FRAMEFX_PRESETS_DIR;
  DIR* d = opendir(dir.c_str());
  CHECK(d != nullptr);
  int count = 0;
  while (d) {
    dirent* e = readdir(d);
    if (!e) break;
    std::string n = e->d_name;
    if (n.size() < 6 || n.compare(n.size() - 5, 5, ".json") != 0 || n == "schema.json") continue;
    std::string text, err;
    Preset p, q;
    CHECK(read_text_file(dir + "/" + n, text));
    const bool ok = preset_from_json(text, p, &err);
    if (!ok) std::printf("  %s: %s\n", n.c_str(), err.c_str());
    CHECK(ok);
    CHECK(preset_from_json(preset_to_json(p), q, &err));
    CHECK(q.name == p.name && q.sharpen.strength == p.sharpen.strength && q.tone.gain == p.tone.gain);
    // Every preset must produce a sane LUT.
    const Rgb out = grade(p, nullptr, {0.5f, 0.5f, 0.5f});
    for (float v : out) CHECK(v >= 0.0f && v <= 1.0f);
    ++count;
  }
  if (d) closedir(d);
  std::printf("presets checked: %d\n", count);
  CHECK(count >= 7);

  Preset clamped;
  CHECK(preset_from_json(R"({"sharpen":{"strength":5},"levels":{"white":0.1}})", clamped, nullptr));
  CHECK(clamped.sharpen.strength == 1.0f && clamped.levels.white == 0.8f);
}

static void test_state_roundtrip() {
  RuntimeState s;
  s.enabled = true;
  s.bypass_right = true;
  s.preset.color.exposure = 0.5f;
  RuntimeState t;
  CHECK(state_from_json(state_to_json(s), t, nullptr));
  CHECK(t.enabled && t.bypass_right && t.preset.color.exposure == 0.5f);
  const Params prm = make_params(t);
  CHECK(prm.flags == (kFlagEnabled | kFlagBypassRight));

  // Custom shader list survives a round trip; presets without it say so.
  RuntimeState sh;
  UserShaderState us;
  us.file = "vignette.glsl";
  us.enabled = false;
  us.params["strength"] = 0.6f;
  sh.preset.shaders.push_back(us);
  RuntimeState back;
  CHECK(state_from_json(state_to_json(sh), back, nullptr));
  CHECK(back.preset.shaders_specified && back.preset.shaders.size() == 1);
  CHECK(back.preset.shaders[0].file == "vignette.glsl" && !back.preset.shaders[0].enabled);
  CHECK(back.preset.shaders[0].params.at("strength") == 0.6f);
  Preset plain;
  CHECK(preset_from_json(R"({"name":"x"})", plain, nullptr) && !plain.shaders_specified);
  Preset sneaky;  // paths outside the shaders folder are dropped
  CHECK(preset_from_json(R"({"shaders":[{"file":"../evil.glsl"}]})", sneaky, nullptr) && sneaky.shaders.empty());
}

static void test_shm() {
  char tmpl[] = "/tmp/framefx-test-XXXXXX";
  char* dir = mkdtemp(tmpl);
  CHECK(dir != nullptr);
  if (!dir) return;
  setenv("XDG_RUNTIME_DIR", dir, 1);
  setenv("XDG_CONFIG_HOME", dir, 1);  // no saved state -> neutral, disabled

  Shm* a = shm_open_or_create(shm_init_from_saved_state, nullptr);
  Shm* b = shm_open_or_create(shm_init_from_saved_state, nullptr);
  CHECK(a && b);
  if (!a || !b) return;
  CHECK(a->magic.load() == kShmMagic);
  CHECK(a->lut_generation == 1);

  Params p;
  p.flags = kFlagEnabled;
  p.sharpen_strength = 0.7f;
  seq_write(a->params, p);
  Params r;
  CHECK(seq_read(b->params, r));
  CHECK(r.sharpen_strength == 0.7f && r.flags == kFlagEnabled);

  std::vector<uint16_t> buf(kLutTexels * 4, 0x3c00);
  uint32_t gen = a->lut_generation;
  lut_write(a, buf.data());
  std::vector<uint16_t> got(kLutTexels * 4, 0);
  CHECK(lut_read_if_new(b, gen, got.data()));
  CHECK(got[123] == 0x3c00);
  CHECK(!lut_read_if_new(b, gen, got.data()));  // nothing new

  // Custom shader blob: write, read once, switch back to built-in.
  uint32_t spv_gen = 0;
  std::vector<uint32_t> blob;
  CHECK(!spv_read_if_new(b, spv_gen, blob));  // fresh state: generation 0, nothing to do
  const std::vector<uint32_t> words = {0x07230203u, 1, 2, 3, 4, 5};
  CHECK(spv_write(a, words.data(), words.size()));
  CHECK(spv_read_if_new(b, spv_gen, blob) && blob == words);
  CHECK(!spv_read_if_new(b, spv_gen, blob));
  CHECK(spv_write(a, nullptr, 0));
  CHECK(spv_read_if_new(b, spv_gen, blob) && blob.empty());
  std::vector<uint32_t> huge(kMaxSpvWords + 1, 0);
  CHECK(!spv_write(a, huge.data(), huge.size()));

  // Custom shader parameters travel with the other params.
  p.user[0] = 0.25f;
  p.user[kMaxUserParams - 1] = 0.75f;
  seq_write(a->params, p);
  CHECK(seq_read(b->params, r) && r.user[0] == 0.25f && r.user[kMaxUserParams - 1] == 0.75f);

  shm_close(a);
  shm_close(b);
  std::string cmd = std::string("rm -rf '") + dir + "'";
  CHECK(std::system(cmd.c_str()) == 0);
}

int main() {
  test_half();
  test_srgb_roundtrip();
  test_neutral_is_identity();
  test_controls_move_in_the_right_direction();
  test_cube();
  test_presets_load_and_roundtrip();
  test_state_roundtrip();
  test_shm();
  if (g_failed) {
    std::printf("%d check(s) failed\n", g_failed);
    return 1;
  }
  std::printf("all tests passed\n");
  return 0;
}
