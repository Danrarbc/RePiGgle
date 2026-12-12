#version 450
// Peggle's sprite vertices (32 bytes): float x, y, z, rhw at dwords 0-3,
// ARGB colour at dword 4, float u, v at dwords 5-6, dword 7 unused. x and y
// are in the game's logical screen; its vertex shader maps them to the
// render target's pixels with c0 (pixels = xy * c0.zw + c0.xy), and the
// hardware takes those as screen positions, not clip space.
#extension GL_GOOGLE_include_directive : require
#include "push.glsl"
layout(location = 0) in vec2 in_pos;
layout(location = 1) in uint in_color;  // the big-endian ARGB word, byte-swapped to host order
layout(location = 2) in vec2 in_uv;
layout(location = 0) out vec4 out_color;
layout(location = 1) out vec2 out_uv;
void main() {
  vec2 px = in_pos * pc.xform.zw + pc.xform.xy;
  gl_Position = vec4(px / pc.misc.zw * 2.0 - 1.0 + pc.misc.xy, 0.0, 1.0);
  out_color = vec4(float((in_color >> 16) & 255u), float((in_color >> 8) & 255u),
                   float(in_color & 255u), float(in_color >> 24)) / 255.0;
  out_uv = in_uv;
}
