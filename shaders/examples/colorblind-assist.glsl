// @name Помощь при дальтонизме (дейтеранопия)
// @description Переносит неразличимые красно-зелёные отличия в различимые оттенки (алгоритм daltonize).
// @stage post
// @param float strength "Сила" 0 1 1
// @param bool simulate "Показать, как видит дейтераноп" 0

vec3 cba_rgb_to_lms(vec3 c) {
  return vec3(dot(vec3(17.8824, 43.5161, 4.11935), c),
              dot(vec3(3.45565, 27.1554, 3.86714), c),
              dot(vec3(0.0299566, 0.184309, 1.46709), c));
}

vec3 cba_lms_to_rgb(vec3 lms) {
  return vec3(dot(vec3(0.0809444479, -0.130504409, 0.116721066), lms),
              dot(vec3(-0.0102485335, 0.0540193266, -0.113614708), lms),
              dot(vec3(-0.000365296938, -0.00412161469, 0.693511405), lms));
}

vec3 fx_effect(vec3 color, FxContext ctx) {
  vec3 lms = cba_rgb_to_lms(color);
  // Deuteranope: the M cone response is predicted from L and S.
  vec3 seen = cba_lms_to_rgb(vec3(lms.x, 0.494207 * lms.x + 1.24827 * lms.z, lms.z));
  if (simulate) return clamp(seen, 0.0, 1.0);
  vec3 err = color - seen;
  vec3 shift = vec3(0.0, 0.7 * err.r + err.g, 0.7 * err.r + err.b);
  return clamp(color + shift * strength, 0.0, 1.0);
}
