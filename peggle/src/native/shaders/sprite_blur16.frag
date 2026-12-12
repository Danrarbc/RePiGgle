#version 450
// Game pixel shader 1ED3120C (120 bytes of ucode, "motion_blur_offset"): the
// average of 16 samples from uv to uv + 15/16 of the game's c0.xy (its
// literal c255 = 1/16, 0, 1, 0 and loop count 16). p0.xy = c0.xy.
#extension GL_GOOGLE_include_directive : require
#include "push.glsl"
layout(set = 0, binding = 0) uniform sampler2D tex0;
layout(location = 0) in vec4 in_color;
layout(location = 1) in vec2 in_uv;
layout(location = 0) out vec4 out_color;
void main() {
  vec4 sum = vec4(0.0);
  for (int i = 0; i < 16; ++i) sum += texture(tex0, in_uv + (float(i) * 0.0625) * pc.p0.xy);
  out_color = sum * 0.0625;
}
