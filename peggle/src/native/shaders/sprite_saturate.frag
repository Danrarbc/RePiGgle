#version 450
// Game pixel shader 3D0AD6F4 (132 bytes of ucode): the level backdrop. Mixes
// texture * colour towards its luminance and scales it, by the game's c1:
//   rgb = mix(t * col, luma, 1 - 2 * c1.z) * 2 * c1.y,  a = t.a * col.a
// (its literal constants: luma weights 0.299 0.587 0.114 and the 2 and 1).
// c1 = 0.5 0.5 0.5 leaves the colour as it is.
#extension GL_GOOGLE_include_directive : require
#include "push.glsl"
layout(set = 0, binding = 0) uniform sampler2D tex0;
layout(location = 0) in vec4 in_color;
layout(location = 1) in vec2 in_uv;
layout(location = 0) out vec4 out_color;
void main() {
  vec4 t = texture(tex0, in_uv);
  vec3 c = t.rgb * in_color.rgb;
  float luma = dot(c, vec3(0.299, 0.587, 0.114));
  out_color = vec4(mix(c, vec3(luma), 1.0 - 2.0 * pc.p0.z) * (2.0 * pc.p0.y), t.a * in_color.a);
}
