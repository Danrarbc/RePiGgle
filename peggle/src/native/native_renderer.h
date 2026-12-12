// RePiGgle native renderer (ported from RePiGgle2's).
//
// A small Vulkan backend for exactly what Peggle draws: textured or
// colour-only sprite strips and fans (pre-transformed screen positions,
// ARGB colour, one texture), alpha blending, linear RGBA8 textures read
// straight from guest memory, one 1280x736 frame target and a resolve of it
// into a front buffer each frame. No render-to-texture, no DXT, no video.
//
// This header knows nothing about the game or the SDK. native_hooks.cpp reads
// the game's Direct3D state and feeds it in as plain descriptions.
//
// Two modes:
//   mirror (default): the SDK GPU path still renders and presents the game;
//     this renderer draws the same frames offscreen in its own Vulkan device
//     (REPIGGLE_NATIVE_DUMP_EVERY writes PPMs to compare).
//   present (REPIGGLE_NATIVE_PRESENT=1): this renderer runs on the SDK's
//     Vulkan device and its frames are what the window shows; the SDK skips
//     its own draws, resolves and presents (native_present.cpp).

#pragma once

#include <vulkan/vulkan.h>

#include <cstdint>
#include <functional>
#include <string>

namespace repiggle::native {

enum class PixelShader : uint8_t {
  kTextured,  // tfetch2D(tf0) * colour (60 bytes of ucode)
  kColor,     // colour only
  kSaturate,  // the level backdrop: texture * colour, saturation and brightness by c1 (132 bytes)
  kBlur16,    // 16 samples along c0.xy, averaged (120 bytes, "motion_blur_offset")
  kGauss13,   // 13-sample blur on a 5x5 diamond (504 bytes)
  kTexAlpha,  // texture * colour, or alpha-only when c50.x > 0 (108 bytes; TU3's sprites)
};

// Xenos texture formats.
enum TextureFormat : uint32_t {
  kFmt8 = 2,     // k_8: one channel (TU3's font and shadow masks), expanded to RGBA
  kFmt8888 = 6,  // k_8_8_8_8: every other texture Peggle uses, and its front buffers
};

inline uint32_t TexelBytes(uint32_t format) { return format == kFmt8 ? 1 : 4; }

struct TextureDesc {
  uint32_t object = 0;        // guest texture object (identity hint)
  uint32_t address = 0;       // guest address of texel data (from the fetch constant)
  uint32_t format = 0;        // TextureFormat
  uint32_t width = 0, height = 0;
  uint32_t pitch_texels = 0;  // row pitch in texels
  bool tiled = false;
  uint32_t endian = 0;
  uint32_t swizzle = 0;       // fetch constant dword 3 bits 1-12: source channel per output
  const uint8_t* host = nullptr;  // host pointer to the texel data
};

struct DrawDesc {
  PixelShader ps = PixelShader::kTextured;
  uint32_t topology = 5;      // Xenos primitive type: 4 list, 5 fan, 6 strip
  uint32_t vertex_count = 0;
  uint32_t stride = 0;        // bytes: 32
  const uint32_t* vertices = nullptr;  // vertex dwords, already in host byte order
  float xform[4] = {0, 0, 1, 1};       // vertex constant c0: offset xy, scale zw
  uint32_t blend = 0x00010001u;        // RB_BLENDCONTROL0
  TextureDesc tex;
  bool has_tex = false;
  float psc[8] = {};                   // per pixel shader values (push constants p0, p1)
};

// A Vulkan device owned by someone else (the SDK), for present mode.
struct ExternalDevice {
  VkInstance instance = VK_NULL_HANDLE;
  VkPhysicalDevice physical_device = VK_NULL_HANDLE;
  VkDevice device = VK_NULL_HANDLE;
  uint32_t queue_family = 0;
  // Runs fn with exclusive use of the queue (the owner's queue lock held).
  std::function<void(const std::function<void(VkQueue)>& fn)> with_queue;
  PFN_vkCmdBeginRenderingKHR cmd_begin_rendering = nullptr;
  PFN_vkCmdEndRenderingKHR cmd_end_rendering = nullptr;
};

// The image the frame is presented into (the SDK presenter's guest output).
struct PresentTarget {
  VkImage image = VK_NULL_HANDLE;
  VkImageView view = VK_NULL_HANDLE;
  VkFormat format = VK_FORMAT_UNDEFINED;
  uint32_t width = 0, height = 0;
  bool written_before = false;  // else its contents/layout are undefined
};

// Present mode: true if REPIGGLE_NATIVE_PRESENT=1.
bool PresentMode();
// True when the native renderer presents every frame (present mode on and
// REPIGGLE_NATIVE_OFF not set): the SDK draws nothing itself then.
bool NativePresents();
// Present mode: fills in the SDK's device. Implemented in native_present.cpp.
bool GetSdkDevice(ExternalDevice* out);
class Renderer;
// Present mode: ends the frame by drawing it into the SDK presenter's output.
void PresentFrame(Renderer* r);
// Present mode: marks the swap packet VdSwap just wrote as "skip" for the SDK.
void AfterVdSwap(uint8_t* base, uint32_t buffer);

class Renderer {
 public:
  // Creates the renderer on first use. Returns nullptr if Vulkan setup failed
  // (logged once); callers then skip native rendering.
  static Renderer* Get();

  virtual ~Renderer() = default;
  virtual void SetRenderTarget(uint32_t surface, uint32_t width, uint32_t height) = 0;
  virtual void SetViewport(uint32_t x, uint32_t y, uint32_t w, uint32_t h) = 0;
  virtual void Clear(uint32_t flags, uint32_t argb) = 0;
  virtual void Draw(const DrawDesc& d) = 0;
  // Copies the current render target into the texture at dest_address.
  // is_frame: this is the end-of-frame copy into a front buffer.
  virtual void Resolve(uint32_t dest_address, uint32_t dest_w, uint32_t dest_h,
                       bool is_frame) = 0;
  // Finishes the frame. With a target, first draws the frame into it and
  // leaves it in SHADER_READ_ONLY_OPTIMAL layout.
  virtual void EndFrame(const PresentTarget* target = nullptr) = 0;
  // Whether there is a finished frame to present.
  virtual bool HasFrame() const = 0;
};

}  // namespace repiggle::native
