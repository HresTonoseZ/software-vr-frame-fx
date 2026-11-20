// @name Плёночное зерно
// @description Шум по яркости, сильнее в средних тонах. Маскирует полосы на градиентах.
// @stage post
// @param float amount "Количество" 0 0.2 0.04
// @param float grain "Размер зерна, px" 1 4 1.5
// @param bool animated "Меняется каждый кадр" 1

vec3 fx_effect(vec3 color, FxContext ctx) {
  ivec2 cell = ivec2(vec2(ctx.pixel) / grain);
  uint salt = animated ? ctx.frame : 0u;
  float n = fx_hash(cell, salt) - 0.5;
  float l = fx_luma(color);
  float midtones = 4.0 * l * (1.0 - l);  // 0 in black and white, 1 at mid grey
  return color + vec3(n * amount * midtones);
}
