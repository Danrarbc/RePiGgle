#version 450
// Game pixel shader 6AADC577 (504 bytes of ucode, g_avSampleOffsets and
// g_avSampleWeights): 13 samples on the diamond |x| + |y| <= 2 steps, each
// weighted by its distance. p0.xy: one step in uv (from the offsets c0-c12);
// p1: the weights at squared distance 0, 1, 2 and 4 (from c16-c28).
// Written out in full: a loop with per-tap branches is slow on the Pi's V3D.
#extension GL_GOOGLE_include_directive : require
#include "push.glsl"
layout(set = 0, binding = 0) uniform sampler2D tex0;
layout(location = 0) in vec4 in_color;
layout(location = 1) in vec2 in_uv;
layout(location = 0) out vec4 out_color;
void main() {
  vec2 s = pc.p0.xy, uv = in_uv;
  vec4 c = texture(tex0, uv) * pc.p1.x;
  c += (texture(tex0, uv + vec2(s.x, 0.0)) + texture(tex0, uv - vec2(s.x, 0.0)) +
        texture(tex0, uv + vec2(0.0, s.y)) + texture(tex0, uv - vec2(0.0, s.y))) * pc.p1.y;
  c += (texture(tex0, uv + s) + texture(tex0, uv - s) + texture(tex0, uv + vec2(s.x, -s.y)) +
        texture(tex0, uv + vec2(-s.x, s.y))) * pc.p1.z;
  c += (texture(tex0, uv + vec2(2.0 * s.x, 0.0)) + texture(tex0, uv - vec2(2.0 * s.x, 0.0)) +
        texture(tex0, uv + vec2(0.0, 2.0 * s.y)) + texture(tex0, uv - vec2(0.0, 2.0 * s.y))) * pc.p1.w;
  out_color = c;
}
