// Colour pipeline baked into a 3D LUT on the CPU. The GPU then does one
// trilinear lookup per pixel, so the number of colour controls costs nothing
// at runtime.
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "preset.h"

namespace framefx {

using Rgb = std::array<float, 3>;

// Parsed Adobe/Resolve .cube 3D LUT.
struct CubeLut {
  int size = 0;
  std::vector<float> rgb;  // size^3 * 3, red fastest
  Rgb domain_min{0, 0, 0};
  Rgb domain_max{1, 1, 1};

  Rgb sample(const Rgb& in) const;  // trilinear, input in display-encoded 0..1
};

bool parse_cube(const std::string& text, CubeLut& out, std::string* err);

// Full colour transform for one display-encoded (sRGB) value in 0..1.
Rgb grade(const Preset& p, const CubeLut* cube, Rgb in);

// Writes kLutTexels RGBA half-float texels (red fastest) into `out`.
void bake_lut(const Preset& p, const CubeLut* cube, uint16_t* out);

uint16_t float_to_half(float f);
float half_to_float(uint16_t h);

float srgb_decode(float v);
float srgb_encode(float v);

}  // namespace framefx
