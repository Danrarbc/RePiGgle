#version 450
// Full-screen triangle for copying the finished frame into the presenter's
// output image. uv_scale picks the frame's part of a larger render target
// (1280x720 of 1280x736) when presenting straight from it.
layout(push_constant) uniform Push { vec2 uv_scale; float filter_mode; } pc;
layout(location = 1) out vec2 out_uv;
void main() {
  vec2 uv = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
  out_uv = uv * pc.uv_scale;
  gl_Position = vec4(uv * 2.0 - 1.0, 0.0, 1.0);
}
