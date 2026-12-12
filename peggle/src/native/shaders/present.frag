#version 450
// Scales the finished frame to the presenter's output image. filter 0:
// bilinear. filter 1: Catmull-Rom (bicubic), sharper than bilinear when
// scaling 720p up to 1080p, in five bilinear fetches: the 4x4 kernel is
// separable, the middle two taps of each axis are merged into one bilinear
// fetch, and the four corner taps (whose weights are tiny) are left out.
layout(set = 0, binding = 0) uniform sampler2D tex0;
layout(push_constant) uniform Push {
  vec2 uv_scale;  // the frame's part of the source (see present.vert)
  float filter_mode;
} pc;
layout(location = 1) in vec2 uv;
layout(location = 0) out vec4 out_color;

void main() {
  if (pc.filter_mode < 0.5) {
    out_color = vec4(texture(tex0, uv).rgb, 1.0);
    return;
  }
  vec2 size = vec2(textureSize(tex0, 0));
  vec2 inv = 1.0 / size;
  vec2 pos = uv * size;
  vec2 t1 = floor(pos - 0.5) + 0.5;  // centre of the texel left of / above pos
  vec2 f = pos - t1;
  // Catmull-Rom weights of the taps at t1-1, t1, t1+1, t1+2.
  vec2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
  vec2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
  vec2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
  vec2 w3 = f * f * (-0.5 + 0.5 * f);
  vec2 w12 = w1 + w2;
  // Keep every fetch inside the frame's part of the source, so the rows
  // below it (1280x736 targets) don't bleed in.
  vec2 lo = 0.5 * inv, hi = pc.uv_scale - 0.5 * inv;
  vec2 p0 = clamp((t1 - 1.0) * inv, lo, hi);
  vec2 p12 = clamp((t1 + w2 / w12) * inv, lo, hi);
  vec2 p3 = clamp((t1 + 2.0) * inv, lo, hi);
  vec3 c = texture(tex0, vec2(p12.x, p0.y)).rgb * (w12.x * w0.y);
  c += texture(tex0, vec2(p0.x, p12.y)).rgb * (w0.x * w12.y);
  c += texture(tex0, p12).rgb * (w12.x * w12.y);
  c += texture(tex0, vec2(p3.x, p12.y)).rgb * (w3.x * w12.y);
  c += texture(tex0, vec2(p12.x, p3.y)).rgb * (w12.x * w3.y);
  float wsum = w12.x * w0.y + w0.x * w12.y + w12.x * w12.y + w3.x * w12.y + w12.x * w3.y;
  // The negative lobes can overshoot at hard edges.
  out_color = vec4(clamp(c / wsum, 0.0, 1.0), 1.0);
}
