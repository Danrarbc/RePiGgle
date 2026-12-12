// RePiGgle native renderer: feed the game's Direct3D calls to it.
//
// Strong overrides of the Direct3D library's functions (addresses per game
// version in variant.h). Each calls the original, so the guest Direct3D code
// still builds its command stream, and hands the same work to
// repiggle::native::Renderer. In mirror mode the SDK GPU path still renders
// and presents; in present mode (native_present.cpp) the SDK skips its GPU
// work and the native frames are presented instead.
//
// Peggle draws everything with DrawPrimitiveUP: strips and fans of 32-byte
// sprite vertices, one texture or none. The pixel shader object's ucode
// size tells the two shaders apart (60 bytes: textured).

#include "generated/default/peggle_init.h"

#include "native_renderer.h"
#include "variant.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <unordered_set>
#include <vector>

namespace repiggle::native {
namespace {

namespace v = peggle::variant;

std::mutex g_mu;

#define LD32(a) REX_LOAD_U32(a)

float LdF32(uint8_t* base, uint32_t a) {
  uint32_t u = LD32(a);
  float f;
  std::memcpy(&f, &u, 4);
  return f;
}

bool Plausible(uint32_t a) { return a >= 0x30000000u && (a & 3u) == 0; }

void Note(uint32_t key, const char* fmt, uint32_t a = 0, uint32_t b = 0) {
  static std::unordered_set<uint32_t> seen;
  if (!seen.insert(key).second) return;
  std::printf("[RP-NATIVE] ");
  std::printf(fmt, a, b);
  std::printf("\n");
  std::fflush(stdout);
}

// Decode a texture object's fetch constant (dwords at tex+28..tex+48).
TextureDesc ReadTexture(uint8_t* base, uint32_t tex) {
  TextureDesc t;
  if (!Plausible(tex)) return t;
  const uint32_t d0 = LD32(tex + 28), d1 = LD32(tex + 32), d2 = LD32(tex + 36),
                 d3 = LD32(tex + 40);
  t.object = tex;
  t.address = d1 & 0xFFFFF000u;
  t.format = d1 & 0x3F;
  t.endian = (d1 >> 6) & 3;
  t.width = (d2 & 0x1FFF) + 1;
  t.height = ((d2 >> 13) & 0x1FFF) + 1;
  t.pitch_texels = ((d0 >> 22) & 0x1FF) << 5;
  t.tiled = (d0 >> 31) != 0;
  t.swizzle = (d3 >> 1) & 0xFFF;
  t.host = t.address ? reinterpret_cast<const uint8_t*>(REX_RAW_ADDR(t.address)) : nullptr;
  return t;
}

std::vector<uint32_t> g_vertex_scratch;

}  // namespace
}  // namespace repiggle::native

using namespace repiggle::native;

// The intro video's frame step. The video library writes its frames to the
// GPU itself, past the hooked Direct3D calls, so the native renderer can't
// show it: in native mode the intro is skipped by reporting the end of the
// video on its first frame (the game then cleans up and goes on as usual).
extern "C" REX_FUNC(PEGGLE_GUEST_FN(PEGGLE_FN_VIDEO_FRAME)) {
  constexpr uint32_t kVideoEnded = 0x16660026;
  if (NativePresents() && ctx.lr == v::kIntroVideoFrameReturn) {
    static bool logged = false;
    if (!logged) {
      logged = true;
      std::fprintf(stderr, "[RP-NATIVE] intro video skipped (native renderer)\n");
    }
    ctx.r3.u64 = kVideoEnded;
    return;
  }
  PEGGLE_GUEST_IMP(PEGGLE_FN_VIDEO_FRAME)(ctx, base);
}

// DrawPrimitiveUP(dev, primType, vertexCount, vertices, stride): 4 vertices
// for a sprite strip, more for fans.
extern "C" REX_FUNC(PEGGLE_GUEST_FN(PEGGLE_FN_D3D_DRAW_UP)) {
  const uint32_t dev = ctx.r3.u32, prim = ctx.r4.u32, count = ctx.r5.u32, vptr = ctx.r6.u32,
                 stride = ctx.r7.u32;
  {
    std::lock_guard<std::mutex> lk(g_mu);
    Renderer* r = Renderer::Get();
    if (r && vptr && count && stride == 32) {
      DrawDesc d;
      d.topology = prim;
      d.stride = stride;
      d.vertex_count = count;
      const uint32_t ps = LD32(dev + v::kDevPixelShader);
      uint32_t ucode_bytes = 0;
      if (Plausible(ps)) ucode_bytes = LD32(ps + LD32(ps + 64) + 44);
      // Pixel shader constants c0-c255 follow the 256 vertex shader ones.
      auto psc = [&](int reg, int comp) {
        return LdF32(base, dev + v::kDevPsConst + 16 * reg + 4 * comp);
      };
      switch (ucode_bytes) {
        case 60: d.ps = PixelShader::kTextured; break;
        case 36: d.ps = PixelShader::kColor; break;
        case 108:  // TU3's sprites: c50.x > 0 means an alpha-only texture
          d.ps = PixelShader::kTexAlpha;
          d.psc[0] = psc(50, 0);
          break;
        case 132:  // the level backdrop: c1 sets saturation and brightness
          d.ps = PixelShader::kSaturate;
          for (int i = 0; i < 4; ++i) d.psc[i] = psc(1, i);
          break;
        case 504: {  // 13 samples: c0-c12 offsets (x outer, -2..2), c16-c28 weights
          d.ps = PixelShader::kGauss13;
          d.psc[0] = psc(12, 0) * 0.5f;  // (2, 0)
          d.psc[1] = psc(8, 1) * 0.5f;   // (0, 2)
          d.psc[4] = psc(22, 0);         // (0, 0)
          d.psc[5] = psc(18, 0);         // (-1, 0)
          d.psc[6] = psc(17, 0);         // (-1, -1)
          d.psc[7] = psc(16, 0);         // (-2, 0)
          break;
        }
        case 120:
          if (!LD32(dev + v::kDevTexture0 + 4) && !LD32(dev + v::kDevTexture0 + 8)) {
            d.ps = PixelShader::kBlur16;
            d.psc[0] = psc(0, 0);
            d.psc[1] = psc(0, 1);
            break;
          }
          [[fallthrough]];
        default:
          d.ps = PixelShader::kColor;
          Note(0x10000000u | ucode_bytes,
               "pixel shader with %u bytes of ucode (object %08X): drawn as colour only",
               ucode_bytes, ps);
          break;
      }
      const uint32_t ndw = d.vertex_count * stride / 4;
      g_vertex_scratch.resize(ndw);
      for (uint32_t i = 0; i < ndw; ++i) g_vertex_scratch[i] = LD32(vptr + 4 * i);
      d.vertices = g_vertex_scratch.data();
      for (int i = 0; i < 4; ++i) d.xform[i] = LdF32(base, dev + v::kDevVsConst + 4 * i);
      if (d.ps == PixelShader::kGauss13 || d.ps == PixelShader::kBlur16) {
        // The blurs' full-screen quads are already in target pixels: their
        // vertex shader doesn't apply the sprites' c0 (still set from them).
        d.xform[0] = d.xform[1] = 0.0f;
        d.xform[2] = d.xform[3] = 1.0f;
      }
      d.blend = LD32(dev + v::kDevBlend);
      if (d.ps != PixelShader::kColor) {
        d.tex = ReadTexture(base, LD32(dev + v::kDevTexture0));
        d.has_tex = d.tex.address != 0;
      }
      r->Draw(d);
    } else if (r && stride != 32) {
      Note(0x20000000u | stride, "DrawPrimitiveUP with a %u-byte stride: not drawn", stride);
    }
  }
  PEGGLE_GUEST_IMP(PEGGLE_FN_D3D_DRAW_UP)(ctx, base);
}

// SetViewport(dev, const D3DVIEWPORT9*): X, Y, Width, Height, MinZ, MaxZ.
extern "C" REX_FUNC(PEGGLE_GUEST_FN(PEGGLE_FN_D3D_SET_VIEWPORT)) {
  const uint32_t vp = ctx.r4.u32;
  {
    std::lock_guard<std::mutex> lk(g_mu);
    if (Renderer* r = Renderer::Get()) {
      r->SetViewport(LD32(vp), LD32(vp + 4), LD32(vp + 8), LD32(vp + 12));
    }
  }
  PEGGLE_GUEST_IMP(PEGGLE_FN_D3D_SET_VIEWPORT)(ctx, base);
}

// SetRenderTarget(dev, index, surface). The surface's padded size is in
// surf+36: bits 3-15 height - 1, bits 16-31 row bytes - 4 (32-bit pixels).
extern "C" REX_FUNC(PEGGLE_GUEST_FN(PEGGLE_FN_D3D_SET_RENDER_TARGET)) {
  const uint32_t index = ctx.r4.u32, surf = ctx.r5.u32;
  {
    std::lock_guard<std::mutex> lk(g_mu);
    Renderer* r = Renderer::Get();
    if (r && index == 0) {
      if (Plausible(surf)) {
        const uint32_t sz = LD32(surf + 36);
        const uint32_t h = ((sz >> 3) & 0x1FFF) + 1;
        const uint32_t w = ((sz >> 16) + 4) / 4;
        r->SetRenderTarget(surf, w, h);
      } else {
        r->SetRenderTarget(0, 0, 0);
      }
    }
  }
  PEGGLE_GUEST_IMP(PEGGLE_FN_D3D_SET_RENDER_TARGET)(ctx, base);
}

// Clear(dev, count, rects, flags, colour, z, stencil). Bit 0 of flags is
// colour; the game clears whole viewports.
extern "C" REX_FUNC(PEGGLE_GUEST_FN(PEGGLE_FN_D3D_CLEAR)) {
  const uint32_t flags = ctx.r6.u32, color = ctx.r7.u32;
  {
    std::lock_guard<std::mutex> lk(g_mu);
    if (Renderer* r = Renderer::Get()) r->Clear(flags, color);
  }
  PEGGLE_GUEST_IMP(PEGGLE_FN_D3D_CLEAR)(ctx, base);
}

// The resolve worker (dev, flags, srcRect, destTexture, ...): a copy of the
// current render target into a texture. Once a frame the engine resolves
// the frame into one of two front buffers.
extern "C" REX_FUNC(PEGGLE_GUEST_FN(PEGGLE_FN_D3D_RESOLVE)) {
  const uint32_t dest = ctx.r6.u32;
  const bool is_frame = uint32_t(ctx.lr) == peggle::variant::kFrameResolveReturn;
  {
    std::lock_guard<std::mutex> lk(g_mu);
    if (Renderer* r = Renderer::Get()) {
      const TextureDesc t = ReadTexture(base, dest);
      if (t.address) r->Resolve(t.address, t.width, t.height, is_frame);
    }
  }
  PEGGLE_GUEST_IMP(PEGGLE_FN_D3D_RESOLVE)(ctx, base);
}

// Present: the end of the frame. In present mode this is where the native
// frame goes to the window.
void ProfileTick();  // profiler.cpp

extern "C" REX_FUNC(PEGGLE_GUEST_FN(PEGGLE_FN_D3D_PRESENT)) {
  ProfileTick();
  {
    std::lock_guard<std::mutex> lk(g_mu);
    if (Renderer* r = Renderer::Get()) {
      if (PresentMode()) {
        PresentFrame(r);
      } else {
        r->EndFrame();
      }
    }
  }
  PEGGLE_GUEST_IMP(PEGGLE_FN_D3D_PRESENT)(ctx, base);
}
