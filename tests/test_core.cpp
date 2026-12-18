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
        const Rgb out = grade(p, in);
        for (int k = 0; k < 3; ++k) worst = std::max(worst, std::fabs(out[k] - in[k]));
      }
  std::printf("neutral max error %.2e\n", worst);
  CHECK(worst < 1e-4f);

  std::vector<uint16_t> lut(kLutTexels * 4);
  bake_lut(p, lut.data());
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
  CHECK(grade(p, grey)[1] > 0.6f);

  p = Preset{};
  p.levels.gamma = 1.3f;
  CHECK(grade(p, grey)[1] > 0.5f);

  p = Preset{};
  p.levels.black = 0.1f;
  CHECK(grade(p, Rgb{0.05f, 0.05f, 0.05f})[0] == 0.0f);

  p = Preset{};
  p.color.saturation = -1.0f;
  const Rgb mono = grade(p, orange);
  CHECK(std::fabs(mono[0] - mono[1]) < 1e-3f && std::fabs(mono[1] - mono[2]) < 1e-3f);

  p = Preset{};
  p.color.temperature = 1.0f;
  const Rgb warm = grade(p, grey);
  CHECK(warm[0] > warm[2]);

  p = Preset{};
  p.color.blue_filter = 1.0f;
  CHECK(grade(p, grey)[2] < 0.5f);

  p = Preset{};
  p.color.contrast = 0.5f;
  CHECK(luma(grade(p, Rgb{0.8f, 0.8f, 0.8f})) > 0.8f);
  CHECK(luma(grade(p, Rgb{0.2f, 0.2f, 0.2f})) < 0.2f);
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
    const Rgb out = grade(p, {0.5f, 0.5f, 0.5f});
    for (float v : out) CHECK(v >= 0.0f && v <= 1.0f);
    ++count;
  }
  if (d) closedir(d);
  std::printf("presets checked: %d\n", count);
  CHECK(count >= 19);

  Preset clamped;
  CHECK(preset_from_json(R"({"sharpen":{"strength":5},"levels":{"white":0.1}})", clamped, nullptr));
  CHECK(clamped.sharpen.strength == ranges::kSharpen.hi && clamped.levels.white == ranges::kWhite.lo);

  // Sharpness above 1 is allowed now.
  Preset strong;
  CHECK(preset_from_json(R"({"sharpen":{"strength":2.5}})", strong, nullptr) && strong.sharpen.strength == 2.5f);

  // same_settings ignores names, catches any slider change.
  Preset x, y;
  y.name = "other";
  CHECK(same_settings(x, y));
  y.tone.gain[2] = 1.1f;
  CHECK(!same_settings(x, y));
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

  // Settings saved by older versions (with a "shaders" list) still load.
  Preset old;
  CHECK(preset_from_json(R"({"name":"old","shaders":[{"file":"x.glsl"}],"sharpen":{"strength":0.4}})", old,
                         nullptr));
  CHECK(old.name == "old" && old.sharpen.strength == 0.4f);
}

static void test_shm() {
  char tmpl[] = "/tmp/framefx-test-XXXXXX";
  char* dir = mkdtemp(tmpl);
  CHECK(dir != nullptr);
  if (!dir) return;
  setenv("XDG_RUNTIME_DIR", dir, 1);
  setenv("XDG_DATA_HOME", dir, 1);  // no saved state -> neutral, disabled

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

  // Stats round trip (the layer writes, the overlay reads).
  Stats st;
  st.gpu_ms = 0.8f;
  st.pass_mode = kPassInjected;
  seq_write(a->stats, st);
  Stats st2;
  CHECK(seq_read(b->stats, st2) && st2.gpu_ms == 0.8f && st2.pass_mode == kPassInjected);

  shm_close(a);
  shm_close(b);
  std::string cmd = std::string("rm -rf '") + dir + "'";
  CHECK(std::system(cmd.c_str()) == 0);
}

// What the layer skips: nothing to do for Neutral, no LUT for colour-neutral settings.
static void test_lite_flags() {
  RuntimeState s;
  CHECK(!s.lite_edges && !s.lite_when_hot);  // off by default: the picture stays as it is
  CHECK((make_params(s).flags & (kFlagLiteEdges | kFlagLiteWhenHot)) == 0);
  s.lite_edges = true;
  CHECK((make_params(s).flags & kFlagLiteEdges) != 0);
  s.lite_edges = false;
  s.lite_when_hot = true;
  CHECK((make_params(s).flags & (kFlagLiteEdges | kFlagLiteWhenHot)) == kFlagLiteWhenHot);
  RuntimeState t;
  CHECK(state_from_json(state_to_json(s), t, nullptr));
  CHECK(!t.lite_edges && t.lite_when_hot);
  CHECK(state_from_json("{\"enabled\": true}", t, nullptr));  // older files: both off
  CHECK(!t.lite_edges && !t.lite_when_hot);
}

static void test_skip_flags() {
  Preset n;
  CHECK(colour_is_neutral(n));
  CHECK(changes_nothing(n));
  RuntimeState s;
  s.preset = n;
  CHECK((make_params(s).flags & kFlagLutIdentity) != 0);

  Preset sharp = n;
  sharp.sharpen.strength = 0.5f;
  CHECK(colour_is_neutral(sharp));
  CHECK(!changes_nothing(sharp));
  Preset dith = n;
  dith.deband.dither = 0.3f;
  CHECK(!changes_nothing(dith));
  Preset deb = n;
  deb.deband.strength = 0.3f;
  CHECK(!changes_nothing(deb));
  Preset warm = n;
  warm.color.temperature = 0.2f;
  CHECK(!colour_is_neutral(warm));
  CHECK(!changes_nothing(warm));
  s.preset = warm;
  CHECK((make_params(s).flags & kFlagLutIdentity) == 0);
  Preset lift = n;
  lift.tone.lift[1] = 0.01f;
  CHECK(!colour_is_neutral(lift));
  // Centre weight and anti-halo do nothing without sharpening.
  Preset knobs = n;
  knobs.sharpen.center_weight = 0.7f, knobs.sharpen.anti_halo = 0.5f;
  CHECK(changes_nothing(knobs));
}

int main() {
  test_half();
  test_srgb_roundtrip();
  test_neutral_is_identity();
  test_controls_move_in_the_right_direction();
  test_presets_load_and_roundtrip();
  test_state_roundtrip();
  test_shm();
  test_skip_flags();
  test_lite_flags();
  if (g_failed) {
    std::printf("%d check(s) failed\n", g_failed);
    return 1;
  }
  std::printf("all tests passed\n");
  return 0;
}
