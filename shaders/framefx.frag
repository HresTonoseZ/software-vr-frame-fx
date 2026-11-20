#version 450
#extension GL_GOOGLE_cpp_style_line_directive : enable
// FrameFX post-process: deband -> sharpen (CAS-style, luma only)
// -> [custom "pre" shaders] -> 3D LUT (all colour controls baked on the CPU)
// -> [custom "post" shaders] -> dither. One read, one write.
//
// This file is also the template for custom shaders: the overlay replaces the
// //@@FX_...@@ markers with the user's code (see docs/custom-shaders.md).
// Built as-is it is the shader embedded in the layer.

// The source is the compositor's frame. SRC_LINEAR: the view returns linear
// values (float formats / sRGB views without a UNORM alias).
// DST_LINEAR: the target view encodes on write (sRGB or float formats).
layout(constant_id = 0) const bool SRC_LINEAR = false;
layout(constant_id = 1) const bool DST_LINEAR = false;
layout(constant_id = 2) const int LUT_SIZE = 33;

layout(set = 0, binding = 0) uniform sampler2D srcTex;
layout(set = 0, binding = 1) uniform sampler3D lutTex;

// Custom shader parameters (packed by the overlay) and frame info.
layout(set = 0, binding = 2, std140) uniform FxUser {
  vec4 header;  // x = time in seconds, y = frame counter
  vec4 p[16];   // 64 parameter floats
} fx_u;

layout(push_constant) uniform PC {
  ivec2 size;
  int eyes;          // 1 = one view per image, 2 = side-by-side
  uint flags;        // bit0 enabled, bit1 bypass right half (A/B)
  float sharpen;     // 0..1
  float antiHalo;    // 0..1
  float centerWeight;// 0..1
  float deband;      // 0..1
  float dither;      // 0..1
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
  p = clamp(p, ivec2(0), pc.size - 1);
  vec3 c = texelFetch(srcTex, p, 0).rgb;
  return SRC_LINEAR ? srgbEncode(c) : c;
}

// PCG hash -> [0,1)
float hash(uvec2 p, uint salt) {
  uint v = p.x * 1664525u + p.y * 1013904223u + salt * 2654435769u;
  v = v * 747796405u + 2891336453u;
  v = ((v >> ((v >> 28u) + 4u)) ^ v) * 277803737u;
  v = (v >> 22u) ^ v;
  return float(v) * (1.0 / 4294967296.0);
}

// 1 in the centre of each eye's view, falling off towards the edges.
float centerMask(ivec2 p) {
  if (pc.centerWeight <= 0.0) return 1.0;
  vec2 view = vec2(pc.size.x / max(pc.eyes, 1), pc.size.y);
  vec2 local = mod(vec2(p) + 0.5, view) / view;
  float r = length((local - 0.5) * 2.0);
  return mix(1.0, 1.0 - smoothstep(0.3, 0.95, r), pc.centerWeight);
}

// ------------------------------------------------------ custom shader API --
// Colours are display-encoded (sRGB-like) 0..1 values unless noted.

struct FxContext {
  ivec2 pixel;   // pixel in the whole frame
  ivec2 size;    // frame size in pixels
  vec2 uv;       // 0..1 over the whole frame
  vec2 eye_uv;   // 0..1 within the current eye's view
  int eye;       // 0 = left, 1 = right (0 when the frame holds one eye)
  float time;    // seconds since the layer started
  uint frame;    // frame counter
};

vec3 fx_source(ivec2 p) { return fetch(p); }             // the original frame, clamped at edges
vec3 fx_source_eye(vec2 eye_uv, int eye) {               // the original frame by eye-relative uv
  vec2 view = vec2(pc.size.x / max(pc.eyes, 1), pc.size.y);
  vec2 px = (clamp(eye_uv, 0.0, 1.0) + vec2(float(eye), 0.0)) * view;
  return fetch(ivec2(px));
}
float fx_luma(vec3 c) { return luma(c); }
vec3 fx_to_linear(vec3 c) { return srgbDecode(c); }
vec3 fx_to_display(vec3 c) { return srgbEncode(c); }
float fx_hash(ivec2 p, uint salt) { return hash(uvec2(p), salt); }

//@@FX_USER_CODE@@

vec3 fx_run_pre(vec3 c, FxContext ctx) {
//@@FX_PRE_CALLS@@
  return c;
}

vec3 fx_run_post(vec3 c, FxContext ctx) {
//@@FX_POST_CALLS@@
  return c;
}

FxContext fx_context(ivec2 p) {
  FxContext ctx;
  ctx.pixel = p;
  ctx.size = pc.size;
  ctx.uv = (vec2(p) + 0.5) / vec2(pc.size);
  int eyes = max(pc.eyes, 1);
  vec2 view = vec2(pc.size.x / eyes, pc.size.y);
  ctx.eye = min(int(float(p.x) / view.x), eyes - 1);
  ctx.eye_uv = (vec2(p) + 0.5 - vec2(float(ctx.eye) * view.x, 0.0)) / view;
  ctx.time = fx_u.header.x;
  ctx.frame = uint(fx_u.header.y);
  return ctx;
}

void main() {
  ivec2 p = ivec2(gl_FragCoord.xy);
  vec4 raw = texelFetch(srcTex, p, 0);
  vec3 c = SRC_LINEAR ? srgbEncode(raw.rgb) : raw.rgb;

  bool bypass = (pc.flags & 1u) == 0u ||
                ((pc.flags & 2u) != 0u && p.x >= pc.size.x / 2);

  if (!bypass) {
    FxContext ctx = fx_context(p);

    // Deband: average 4 random taps if they are all close to the centre.
    if (pc.deband > 0.0) {
      float radius = mix(4.0, 16.0, hash(uvec2(p), 1u));
      float ang = hash(uvec2(p), 2u) * 6.2831853;
      vec2 o = vec2(cos(ang), sin(ang)) * radius;
      ivec2 a = ivec2(o), b = ivec2(-o.y, o.x);
      vec3 s0 = fetch(p + a), s1 = fetch(p - a), s2 = fetch(p + b), s3 = fetch(p - b);
      vec3 avg = (s0 + s1 + s2 + s3) * 0.25;
      vec3 d = max(max(abs(s0 - c), abs(s1 - c)), max(abs(s2 - c), abs(s3 - c)));
      float thr = pc.deband * (4.0 / 255.0);
      if (max(d.r, max(d.g, d.b)) < thr) c = avg;
    }

    // Contrast-adaptive sharpening on the cross neighbourhood, applied to
    // luma only so the compositor's chromatic aberration correction survives.
    if (pc.sharpen > 0.0) {
      vec3 n = fetch(p + ivec2(0, -1)), s = fetch(p + ivec2(0, 1));
      vec3 e = fetch(p + ivec2(1, 0)), w = fetch(p + ivec2(-1, 0));
      vec3 mn = min(c, min(min(n, s), min(e, w)));
      vec3 mx = max(c, max(max(n, s), max(e, w)));
      vec3 amp = sqrt(clamp(min(mn, 1.0 - mx) / max(mx, vec3(1e-4)), 0.0, 1.0));
      vec3 wgt = amp * (-0.2 * pc.sharpen);
      vec3 sharp = (c + (n + s + e + w) * wgt) / (1.0 + 4.0 * wgt);

      float lc = luma(c);
      float ls = luma(sharp);
      float lmin = min(lc, min(min(luma(n), luma(s)), min(luma(e), luma(w))));
      float lmax = max(lc, max(max(luma(n), luma(s)), max(luma(e), luma(w))));
      ls = mix(ls, clamp(ls, lmin, lmax), pc.antiHalo);
      c += vec3((ls - lc) * centerMask(p));
    }

    c = clamp(fx_run_pre(clamp(c, 0.0, 1.0), ctx), 0.0, 1.0);

    // All colour work in one trilinear lookup.
    float scale = float(LUT_SIZE - 1) / float(LUT_SIZE);
    float offset = 0.5 / float(LUT_SIZE);
    c = texture(lutTex, c * scale + offset).rgb;

    c = fx_run_post(c, ctx);

    // Triangular dither, +-1 LSB at full strength.
    if (pc.dither > 0.0) {
      float t = hash(uvec2(p), 3u) + hash(uvec2(p), 4u) - 1.0;
      c += vec3(t * pc.dither / 255.0);
    }
  }

  c = clamp(c, 0.0, 1.0);
  outColor = vec4(DST_LINEAR ? srgbDecode(c) : c, raw.a);
}
