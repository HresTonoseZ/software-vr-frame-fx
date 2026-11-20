// Colour pipeline baked into a 3D LUT on the CPU. The GPU then does one
// trilinear lookup per pixel, so the number of colour controls costs nothing
// at runtime.
#pragma once

#include <array>
#include <cstdint>

#include "preset.h"

namespace framefx {

using Rgb = std::array<float, 3>;

// Full colour transform for one display-encoded (sRGB) value in 0..1.
Rgb grade(const Preset& p, Rgb in);

// Writes kLutTexels RGBA half-float texels (red fastest) into `out`.
void bake_lut(const Preset& p, uint16_t* out);

uint16_t float_to_half(float f);
float half_to_float(uint16_t h);

float srgb_decode(float v);
float srgb_encode(float v);

}  // namespace framefx
