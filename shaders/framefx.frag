#version 450
// FrameFX post-process: deband -> sharpen (CAS-style, luma only) -> 3D LUT
// (every colour control is baked into the LUT on the CPU) -> dither.
// One read and one write per pixel; disabled stages cost nothing (uniform
// branches on push constants).

// Half precision (fp16) for the colour maths: about 0.2-0.5 ms less per frame
// on the Steam Frame. Pixels move by at most 1-3 levels of 255 against full
// precision (tests/bench). The noise hash and the deband tap positions stay in
// full precision, so the pattern is the same.
precision mediump float;
precision highp int;  // integer maths (hash, indices) stays exact

// SRC_LINEAR: the source view returns linear values (float formats).
// DST_LINEAR: the target view encodes on write (sRGB or float formats).
layout(constant_id = 0) const bool SRC_LINEAR = false;
layout(constant_id = 1) const bool DST_LINEAR = false;
layout(constant_id = 2) const int LUT_SIZE = 33;

layout(set = 0, binding = 0) uniform sampler2D srcTex;
layout(set = 0, binding = 1) uniform sampler3D lutTex;
// Lit span of every row and eye (shaders/lens_scan.comp): what the lenses show.
layout(set = 0, binding = 2) readonly buffer Spans {
  uint valid;
  uint v[];  // lo[height * eyes], then hi[height * eyes]
} spans;
// Pixels this far outside a row's lit span are left as they are. The margin
// covers the deband reach, so the edge of the picture is processed as before.
const int LENS_MARGIN = 16;

layout(push_constant) uniform PC {
  ivec2 size;
  int eyes;           // 1 = one view per image, 2 = side-by-side
  uint flags;         // bit0 enabled, bit1 bypass right half (A/B), bit2 LUT is the identity (not used here)
  float sharpen;      // 0..3 (1 = full CAS, above 1 extrapolates)
  float antiHalo;     // 0..1
  float centerWeight; // 0..1
  float deband;       // 0..2
  float dither;       // 0..2
} pc;

layout(location = 0) out vec4 outColor;

vec3 srgbEncode(vec3 c) {
  c = max(c, vec3(0.0));
  return mix(c * 12.92, 1.055 * pow(c, vec3(1.0 / 2.4)) - 0.055, step(vec3(0.0031308), c));
}
vec3 srgbDecode(vec3 c) {
  c = max(c, vec3(0.0));
  return mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), step(vec3(0.04045), c));
}

float luma(vec3 c) { return dot(c, vec3(0.2126, 0.7152, 0.0722)); }

vec3 fetch(ivec2 p) {
  vec3 c = texelFetch(srcTex, clamp(p, ivec2(0), pc.size - 1), 0).rgb;
  return SRC_LINEAR ? srgbEncode(c) : c;
}

// PCG hash -> [0,1)
highp float hash(uvec2 p, uint salt) {
  uint v = p.x * 1664525u + p.y * 1013904223u + salt * 2654435769u;
  v = v * 747796405u + 2891336453u;
  v = ((v >> ((v >> 28u) + 4u)) ^ v) * 277803737u;
  v = (v >> 22u) ^ v;
  return float(v) * (1.0 / 4294967296.0);
}

// 1 in the centre of each eye's view, falling off towards the edges.
// Distance from the eye's centre: 0 centre, 1 edge midpoints of the eye view.
float eyeRadius(ivec2 p) {
  vec2 view = vec2(pc.size.x / max(pc.eyes, 1), pc.size.y);
  vec2 local = mod(vec2(p) + 0.5, view) / view;
  return length((local - 0.5) * 2.0);
}

// Lighter lens edges (flag bit 3, off by default): no debanding and no
// sharpening towards the lens edges, where the lenses blur anyway. Sharpening
// fades out between these radii, debanding stops at the outer one.
const float LITE_FROM = 0.62, LITE_TO = 0.72;

float centerMask(ivec2 p) {
  vec2 view = vec2(pc.size.x / max(pc.eyes, 1), pc.size.y);
  vec2 local = mod(vec2(p) + 0.5, view) / view;
  float r = length((local - 0.5) * 2.0);
  return mix(1.0, 1.0 - smoothstep(0.3, 0.95, r), pc.centerWeight);
}

void main() {
  ivec2 p = ivec2(gl_FragCoord.xy);
  vec4 raw = texelFetch(srcTex, p, 0);

  // Outside what the lenses show (pure black there): nothing to do.
  bool outside = false;
  if (spans.valid != 0u) {
    int eyes = max(pc.eyes, 1);
    int view = pc.size.x / eyes;
    int eye = min(p.x / view, eyes - 1);
    int lx = p.x - eye * view;
    uint i = uint(p.y * eyes + eye);
    uint lo = spans.v[i], hi = spans.v[uint(pc.size.y * eyes) + i];
    outside = lo > hi || lx + LENS_MARGIN < int(lo) || lx > int(hi) + LENS_MARGIN;
  }

  // Passthrough (processing off, the A/B half, or outside the lenses): no
  // decode/encode round trip beyond what the target format needs.
  if (outside || (pc.flags & 1u) == 0u || ((pc.flags & 2u) != 0u && p.x >= pc.size.x / 2)) {
    vec3 o = raw.rgb;
    if (DST_LINEAR && !SRC_LINEAR) o = srgbDecode(o);
    if (!DST_LINEAR && SRC_LINEAR) o = srgbEncode(o);
    outColor = vec4(o, raw.a);
    return;
  }

  vec3 c = SRC_LINEAR ? srgbEncode(raw.rgb) : raw.rgb;

  // Deband: average 4 random taps if they are all close to the centre. The
  // first tap decides alone when it is already too far: the other three (the
  // costly scattered reads) are then skipped. Same result, fewer reads.
  bool lite = (pc.flags & 8u) != 0u;
  float rEye = lite ? eyeRadius(p) : 0.0;
  if (pc.deband > 0.0 && rEye < LITE_TO) {
    highp float radius = mix(4.0, 16.0, hash(uvec2(p), 1u));
    highp float ang = hash(uvec2(p), 2u) * 6.2831853;
    highp vec2 o = vec2(cos(ang), sin(ang)) * radius;
    ivec2 a = ivec2(o), b = ivec2(-o.y, o.x);
    float thr = pc.deband * (4.0 / 255.0);
    vec3 s0 = fetch(p + a);
    vec3 d0 = abs(s0 - c);
    if (max(d0.r, max(d0.g, d0.b)) < thr) {
      vec3 s1 = fetch(p - a), s2 = fetch(p + b), s3 = fetch(p - b);
      vec3 d = max(max(d0, abs(s1 - c)), max(abs(s2 - c), abs(s3 - c)));
      if (max(d.r, max(d.g, d.b)) < thr) c = (s0 + s1 + s2 + s3) * 0.25;
    }
  }

  // Contrast-adaptive sharpening on the cross neighbourhood, luma only so the
  // compositor's chromatic aberration correction survives.
  // A zero centre mask (corners at full centre weight) means no change: skipped.
  float mask = 0.0;
  if (pc.sharpen > 0.0) mask = pc.centerWeight > 0.0 ? centerMask(p) : 1.0;
  if (lite) mask *= 1.0 - smoothstep(LITE_FROM, LITE_TO, rEye);
  if (mask > 0.0) {
    vec3 n = fetch(p + ivec2(0, -1)), s = fetch(p + ivec2(0, 1));
    vec3 e = fetch(p + ivec2(1, 0)), w = fetch(p + ivec2(-1, 0));
    vec3 mn = min(c, min(min(n, s), min(e, w)));
    vec3 mx = max(c, max(max(n, s), max(e, w)));
    // Full-strength CAS (weight -0.2 keeps the denominator positive), then the
    // luma change is scaled by the slider so values above 1 extrapolate safely.
    vec3 amp = sqrt(clamp(min(mn, 1.0 - mx) / max(mx, vec3(1e-4)), 0.0, 1.0));
    vec3 wgt = amp * -0.2;
    vec3 sharp = (c + (n + s + e + w) * wgt) / (1.0 + 4.0 * wgt);

    float lc = luma(c);
    float ls = lc + (luma(sharp) - lc) * pc.sharpen;
    if (pc.antiHalo > 0.0) {
      float ln = luma(n), lsS = luma(s), le = luma(e), lw = luma(w);
      float lmin = min(lc, min(min(ln, lsS), min(le, lw)));
      float lmax = max(lc, max(max(ln, lsS), max(le, lw)));
      ls = mix(ls, clamp(ls, lmin, lmax), pc.antiHalo);
    }
    c += vec3((ls - lc) * mask);
  }

  // All colour work in one trilinear lookup. Always taken, also when the LUT is
  // the identity: its half-float rounding is part of the image (skipping it
  // moves ~3% of the pixels by one level), and Neutral skips the whole pass.
  c = clamp(c, 0.0, 1.0);
  c = texture(lutTex, c * (float(LUT_SIZE - 1) / float(LUT_SIZE)) + 0.5 / float(LUT_SIZE)).rgb;

  // Triangular dither, +-1 LSB at full strength.
  if (pc.dither > 0.0) c += vec3((hash(uvec2(p), 3u) + hash(uvec2(p), 4u) - 1.0) * pc.dither / 255.0);

  c = clamp(c, 0.0, 1.0);
  outColor = vec4(DST_LINEAR ? srgbDecode(c) : c, raw.a);
}
