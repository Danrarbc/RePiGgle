#version 450
// Game pixel shader 8646003D (108 bytes of ucode), the sprite shader of
// Title Update 3: texture * colour, or with c50.x > 0 an alpha-only texture
// (colour from the vertices, alpha = texture alpha * vertex alpha).
#extension GL_GOOGLE_include_directive : require
#include "push.glsl"
layout(set = 0, binding = 0) uniform sampler2D tex0;
layout(location = 0) in vec4 in_color;
layout(location = 1) in vec2 in_uv;
layout(location = 0) out vec4 out_color;
void main() {
  vec4 t = texture(tex0, in_uv);
  vec3 rgb = pc.p0.x > 0.0 ? in_color.rgb : t.rgb * in_color.rgb;
  out_color = vec4(rgb, t.a * in_color.a);
}
