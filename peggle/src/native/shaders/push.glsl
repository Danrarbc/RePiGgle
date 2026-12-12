// Push constants shared by the sprite shaders (64 bytes; the Pi 4's V3DV
// driver allows 256).
layout(push_constant) uniform Push {
  vec4 xform;  // the game's vertex constant c0: xy offset, zw scale (logical -> target pixels)
  vec4 misc;   // xy: pixel-centre shift in NDC; zw: render target size in pixels
  vec4 p0;     // per pixel shader, from the game's pixel shader constants (see each shader)
  vec4 p1;
} pc;
