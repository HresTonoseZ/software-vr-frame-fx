// @name Чёткость (локальный контраст)
// @description Усиливает крупные детали и объём, в отличие от резкости, которая работает с мелкими краями.
// @stage pre
// @param float amount "Сила" 0 1 0.3
// @param float radius "Радиус, px" 2 12 6

vec3 fx_effect(vec3 color, FxContext ctx) {
  int r = int(radius);
  int d = int(radius * 0.7);
  ivec2 p = ctx.pixel;
  // Cheap 8-tap blur of the original frame.
  vec3 blur = fx_source(p + ivec2(r, 0)) + fx_source(p - ivec2(r, 0)) +
              fx_source(p + ivec2(0, r)) + fx_source(p - ivec2(0, r)) +
              fx_source(p + ivec2(d, d)) + fx_source(p - ivec2(d, d)) +
              fx_source(p + ivec2(d, -d)) + fx_source(p - ivec2(d, -d));
  blur *= 0.125;
  // Limit the boost so strong edges do not get halos.
  float detail = clamp(fx_luma(color) - fx_luma(blur), -0.1, 0.1);
  return color + vec3(detail * amount);
}
