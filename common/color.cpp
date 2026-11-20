#include "color.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <locale>
#include <sstream>

namespace framefx {

static float clamp01(float v) { return std::min(1.0f, std::max(0.0f, v)); }
static float luma(const Rgb& c) { return 0.2126f * c[0] + 0.7152f * c[1] + 0.0722f * c[2]; }

float srgb_decode(float v) {
  v = std::max(0.0f, v);
  return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f);
}

float srgb_encode(float v) {
  v = std::max(0.0f, v);
  return v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f;
}

static Rgb decode(const Rgb& c) { return {srgb_decode(c[0]), srgb_decode(c[1]), srgb_decode(c[2])}; }
static Rgb encode(const Rgb& c) { return {srgb_encode(c[0]), srgb_encode(c[1]), srgb_encode(c[2])}; }

Rgb grade(const Preset& p, const CubeLut* cube, Rgb v) {
  // 1. Levels, display-encoded (like a Photoshop levels dialog).
  const float range = std::max(1e-4f, p.levels.white - p.levels.black);
  for (float& x : v) {
    x = clamp01((x - p.levels.black) / range);
    if (p.levels.gamma != 1.0f) x = std::pow(x, 1.0f / p.levels.gamma);
  }

  // 2. Linear-light operations.
  Rgb l = decode(v);

  if (p.color.exposure != 0.0f) {
    const float k = std::exp2(p.color.exposure);
    for (float& x : l) x *= k;
  }

  if (p.color.temperature != 0.0f || p.color.tint != 0.0f) {
    const float t = p.color.temperature, m = p.color.tint;
    Rgb g = {(1.0f + 0.12f * t) * (1.0f + 0.05f * m), 1.0f - 0.10f * m,
             (1.0f - 0.12f * t) * (1.0f + 0.05f * m)};
    const float norm = luma(g);  // keep brightness constant
    for (int i = 0; i < 3; ++i) l[i] *= g[i] / norm;
  }

  if (p.color.contrast != 0.0f) {
    // Power curve pivoting on 18% grey.
    const float k = 1.0f + 0.5f * p.color.contrast;
    for (float& x : l) x = x > 0.0f ? 0.18f * std::pow(x / 0.18f, k) : 0.0f;
  }

  if (p.color.blue_filter != 0.0f) {
    l[1] *= 1.0f - 0.15f * p.color.blue_filter;
    l[2] *= 1.0f - 0.60f * p.color.blue_filter;
  }

  // 3. Lift / gamma / gain, display-encoded (ASC-CDL-like).
  v = encode({clamp01(l[0]), clamp01(l[1]), clamp01(l[2])});
  for (int i = 0; i < 3; ++i) {
    float x = p.tone.gain[i] * (v[i] + p.tone.lift[i] * (1.0f - v[i]));
    x = std::max(0.0f, x);
    if (p.tone.gamma[i] != 1.0f) x = std::pow(x, 1.0f / p.tone.gamma[i]);
    v[i] = clamp01(x);
  }

  // 4. Saturation and vibrance in linear light, luma preserving.
  if (p.color.saturation != 0.0f || p.color.vibrance != 0.0f) {
    l = decode(v);
    const float y = luma(l);
    const float mx = std::max({l[0], l[1], l[2]});
    const float mn = std::min({l[0], l[1], l[2]});
    const float sat = mx > 1e-6f ? (mx - mn) / mx : 0.0f;
    const float s = (1.0f + p.color.saturation) * (1.0f + p.color.vibrance * (1.0f - sat));
    for (float& x : l) x = clamp01(y + (x - y) * s);
    v = encode(l);
  }

  // 5. Optional creative LUT (expects display-encoded input).
  if (cube && cube->size >= 2 && p.lut && p.lut->mix > 0.0f) {
    const Rgb c = cube->sample(v);
    const float m = p.lut->mix;
    for (int i = 0; i < 3; ++i) v[i] = clamp01(v[i] + (c[i] - v[i]) * m);
  }
  return v;
}

void bake_lut(const Preset& p, const CubeLut* cube, uint16_t* out) {
  const float inv = 1.0f / float(kLutSize - 1);
  size_t o = 0;
  for (int b = 0; b < kLutSize; ++b)
    for (int g = 0; g < kLutSize; ++g)
      for (int r = 0; r < kLutSize; ++r) {
        const Rgb c = grade(p, cube, {r * inv, g * inv, b * inv});
        out[o++] = float_to_half(c[0]);
        out[o++] = float_to_half(c[1]);
        out[o++] = float_to_half(c[2]);
        out[o++] = float_to_half(1.0f);
      }
}

Rgb CubeLut::sample(const Rgb& in) const {
  const int n = size;
  float f[3];
  int i0[3], i1[3];
  for (int k = 0; k < 3; ++k) {
    const float span = std::max(1e-6f, domain_max[k] - domain_min[k]);
    const float t = clamp01((in[k] - domain_min[k]) / span) * float(n - 1);
    i0[k] = std::min(n - 1, int(t));
    i1[k] = std::min(n - 1, i0[k] + 1);
    f[k] = t - float(i0[k]);
  }
  auto at = [&](int r, int g, int b, int ch) { return rgb[(size_t(b) * n * n + size_t(g) * n + r) * 3 + ch]; };
  Rgb res{};
  for (int ch = 0; ch < 3; ++ch) {
    const float c000 = at(i0[0], i0[1], i0[2], ch), c100 = at(i1[0], i0[1], i0[2], ch);
    const float c010 = at(i0[0], i1[1], i0[2], ch), c110 = at(i1[0], i1[1], i0[2], ch);
    const float c001 = at(i0[0], i0[1], i1[2], ch), c101 = at(i1[0], i0[1], i1[2], ch);
    const float c011 = at(i0[0], i1[1], i1[2], ch), c111 = at(i1[0], i1[1], i1[2], ch);
    const float c00 = c000 + (c100 - c000) * f[0], c10 = c010 + (c110 - c010) * f[0];
    const float c01 = c001 + (c101 - c001) * f[0], c11 = c011 + (c111 - c011) * f[0];
    const float c0 = c00 + (c10 - c00) * f[1], c1 = c01 + (c11 - c01) * f[1];
    res[ch] = c0 + (c1 - c0) * f[2];
  }
  return res;
}

bool parse_cube(const std::string& text, CubeLut& out, std::string* err) {
  std::istringstream in(text);
  in.imbue(std::locale::classic());
  CubeLut lut;
  std::string line;
  while (std::getline(in, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    const size_t first = line.find_first_not_of(" \t");
    if (first == std::string::npos || line[first] == '#') continue;
    std::istringstream ls(line.substr(first));
    ls.imbue(std::locale::classic());
    std::string word;
    ls >> word;
    if (word == "TITLE") continue;
    if (word == "LUT_1D_SIZE") {
      if (err) *err = "1D .cube LUTs are not supported";
      return false;
    }
    if (word == "LUT_3D_SIZE") {
      ls >> lut.size;
      if (lut.size < 2 || lut.size > 129) {
        if (err) *err = "LUT_3D_SIZE out of range";
        return false;
      }
      lut.rgb.reserve(size_t(lut.size) * lut.size * lut.size * 3);
      continue;
    }
    if (word == "DOMAIN_MIN") {
      ls >> lut.domain_min[0] >> lut.domain_min[1] >> lut.domain_min[2];
      continue;
    }
    if (word == "DOMAIN_MAX") {
      ls >> lut.domain_max[0] >> lut.domain_max[1] >> lut.domain_max[2];
      continue;
    }
    // Data row: three floats.
    std::istringstream ds(line.substr(first));
    ds.imbue(std::locale::classic());
    float r, g, b;
    if (!(ds >> r >> g >> b)) {
      if (err) *err = "unexpected line: " + line;
      return false;
    }
    lut.rgb.push_back(r);
    lut.rgb.push_back(g);
    lut.rgb.push_back(b);
  }
  const size_t want = size_t(lut.size) * lut.size * lut.size * 3;
  if (lut.size == 0 || lut.rgb.size() != want) {
    if (err) *err = "LUT data size does not match LUT_3D_SIZE";
    return false;
  }
  out = std::move(lut);
  return true;
}

uint16_t float_to_half(float f) {
  uint32_t x;
  std::memcpy(&x, &f, 4);
  const uint32_t sign = (x >> 16) & 0x8000u;
  const uint32_t raw_exp = (x >> 23) & 0xffu;
  uint32_t mant = x & 0x7fffffu;
  if (raw_exp == 0xffu) return uint16_t(sign | 0x7c00u | (mant ? 0x200u : 0u));
  const int32_t exp = int32_t(raw_exp) - 127 + 15;
  if (exp >= 31) return uint16_t(sign | 0x7c00u);
  if (exp <= 0) {
    if (exp < -10) return uint16_t(sign);
    mant |= 0x800000u;
    const uint32_t shift = uint32_t(14 - exp);
    uint32_t h = mant >> shift;
    const uint32_t rem = mant & ((1u << shift) - 1u);
    const uint32_t halfway = 1u << (shift - 1u);
    if (rem > halfway || (rem == halfway && (h & 1u))) ++h;
    return uint16_t(sign | h);
  }
  uint32_t h = (uint32_t(exp) << 10) | (mant >> 13);
  const uint32_t rem = mant & 0x1fffu;
  if (rem > 0x1000u || (rem == 0x1000u && (h & 1u))) ++h;  // carry into exponent is correct
  return uint16_t(sign | h);
}

float half_to_float(uint16_t h) {
  const uint32_t sign = uint32_t(h & 0x8000u) << 16;
  const uint32_t e = (h >> 10) & 0x1fu;
  const uint32_t m = h & 0x3ffu;
  uint32_t bits;
  if (e == 0) {
    if (m == 0) {
      bits = sign;
    } else {
      const float v = std::ldexp(float(m), -24);
      return sign ? -v : v;
    }
  } else if (e == 31) {
    bits = sign | 0x7f800000u | (m << 13);
  } else {
    bits = sign | ((e - 15u + 127u) << 23) | (m << 13);
  }
  float f;
  std::memcpy(&f, &bits, 4);
  return f;
}

}  // namespace framefx
