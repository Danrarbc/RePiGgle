#version 450
// Game pixel shader E1C8EEFD: tfetch2D(tf0, uv) * colour.
layout(set = 0, binding = 0) uniform sampler2D tex0;
layout(location = 0) in vec4 in_color;
layout(location = 1) in vec2 in_uv;
layout(location = 0) out vec4 out_color;
void main() { out_color = texture(tex0, in_uv) * in_color; }
