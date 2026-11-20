#include "color.h"

#include <algorithm>
#include <cmath>
#include <cstring>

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

Rgb grade(const Preset& p, Rgb v) {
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
    const Rgb g = {(1.0f + 0.12f * t) * (1.0f + 0.05f * m), 1.0f - 0.10f * m, (1.0f - 0.12f * t) * (1.0f + 0.05f * m)};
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
  return v;
}

void bake_lut(const Preset& p, uint16_t* out) {
  const float inv = 1.0f / float(kLutSize - 1);
  size_t o = 0;
  for (int b = 0; b < kLutSize; ++b)
    for (int g = 0; g < kLutSize; ++g)
      for (int r = 0; r < kLutSize; ++r) {
        const Rgb c = grade(p, {r * inv, g * inv, b * inv});
        out[o++] = float_to_half(c[0]);
        out[o++] = float_to_half(c[1]);
        out[o++] = float_to_half(c[2]);
        out[o++] = float_to_half(1.0f);
      }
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
