// @name Виньетка
// @description Мягкое затемнение к краям каждого глаза. Скрывает края линз и помогает от укачивания.
// @stage post
// @param float strength "Сила" 0 1 0.4
// @param float radius "Радиус" 0.3 1.5 0.85
// @param float softness "Мягкость" 0.05 1 0.45

vec3 fx_effect(vec3 color, FxContext ctx) {
  // 0 in the centre of the eye's view, 1 at the middle of its edges.
  float r = length((ctx.eye_uv - 0.5) * 2.0);
  float keep = 1.0 - smoothstep(radius - softness, radius + softness, r);
  return color * mix(1.0, keep, strength);
}
