#version 450
// Game pixel shaders 20ECD7C5 / A4A965C1: the interpolated colour.
layout(location = 0) in vec4 in_color;
layout(location = 1) in vec2 in_uv;
layout(location = 0) out vec4 out_color;
void main() { out_color = in_color; }
