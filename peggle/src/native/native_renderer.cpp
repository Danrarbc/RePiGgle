// RePiGgle native renderer: Vulkan implementation. See native_renderer.h.
// Ported from RePiGgle2's renderer and cut down to what Peggle draws.
//
// Two frame slots (command buffer, fence, descriptor pool): a submit doesn't
// wait for the GPU, so the game records frame N+1 while the GPU draws frame N.
// Staging and vertex memory are rings shared by the slots; an allocation that
// would overwrite memory the other slot's submission still reads waits for it.
// The Pi's V3DV limits are respected: no bindless, no descriptor indexing,
// 32 bytes of push constants, dynamic rendering.
//
// Environment:
//   REPIGGLE_NATIVE_DUMP_EVERY    write the frame as a PPM every N frames
//                                 (default 0 = off; at most 40 files)
//   REPIGGLE_NATIVE_HALF_PIXEL    1 shifts positions by half a pixel (D3D9
//                                 pixel centres); default 0
//   REPIGGLE_NATIVE_CLEAR_LOAD    1 (default): a pass that starts with a clear
//                                 clears as it loads; 0 loads and then clears
//   REPIGGLE_NATIVE_DIRECT_PRESENT  1 (default): when the game never samples
//                                 the frame's front buffer, present straight
//                                 from the render target and skip the copy
//   REPIGGLE_NATIVE_STATS_FRAMES  log fps, draws, GPU time and uploads every
//                                 N frames (default 0 = off)
//   REPIGGLE_NATIVE_GPU_TIME      1: measure GPU time per frame with timestamp
//                                 queries for the stats (default 0: they stall
//                                 the GPU on the Pi, so the stats show 0)
//   REPIGGLE_NATIVE_TEX_BUDGET_MB texture memory to keep (default 1/8 of RAM)
//   REPIGGLE_NATIVE_DRAWLIST_FRAME  log every draw of this frame (default 0 = off)
//   REPIGGLE_NATIVE_SKIP_UNCHANGED  1 (default): the start of a level frame (the
//                                backdrop and its two blurs) is held back and
//                                reused when it would come out the same
//   REPIGGLE_NATIVE_HALF_BACKDROP  1 (default): that backdrop is drawn at half
//                                resolution and scaled up under the frame
//   REPIGGLE_NATIVE_BACKDROP_REFRESH  redraw the backdrop when only its moving
//                                parts (the scrolling sky) changed, every N
//                                frames (default 2; 0: never, it is redrawn when
//                                anything else changes, such as the level)
//   REPIGGLE_NATIVE_SLOTS         command buffers in rotation (2 or 3, default
//                                 3): with 3 the game runs up to two frames
//                                 ahead of the GPU instead of one, so a slow
//                                 GPU frame doesn't stall the game thread.
//   REPIGGLE_NATIVE_DEBUG         measuring only: 1 no draws, 2 no textures,
//                                3 no blending (default 0)
//   REPIGGLE_NATIVE_PRESENT_FILTER  1: Catmull-Rom scaling to the window
//                                 (default 0: bilinear)

#include "native_renderer.h"

#include <vulkan/vulkan.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <unistd.h>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace repiggle::native {
namespace {

// SPIR-V generated at build time from shaders/*.{vert,frag}.
#include "sprite_vert.h"
#include "sprite_tex_frag.h"
#include "sprite_color_frag.h"
#include "sprite_saturate_frag.h"
#include "sprite_texalpha_frag.h"
#include "sprite_blur16_frag.h"
#include "sprite_gauss13_frag.h"
#include "present_vert.h"
#include "present_frag.h"

// Log lines are written by a thread of their own: the renderer runs on the
// game's thread, and a write to the log (on the Pi, an SD card) can block.
class LogWriter {
 public:
  static LogWriter& Get() {
    static LogWriter* w = new LogWriter();  // never destroyed: logging may run during exit
    return *w;
  }
  void Push(std::string line) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (queue_.size() >= 4096) {
        ++dropped_;
        return;
      }
      queue_.push_back(std::move(line));
    }
    cv_.notify_one();
  }
  void Drain() {
    std::vector<std::string> lines;
    size_t dropped;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      lines.swap(queue_);
      dropped = dropped_;
      dropped_ = 0;
    }
    if (lines.empty() && !dropped) return;
    std::lock_guard<std::mutex> write_lock(write_mutex_);
    for (const std::string& l : lines) std::fputs(l.c_str(), stdout);
    if (dropped) std::printf("[RP-NATIVE] (%zu log lines dropped)\n", dropped);
    std::fflush(stdout);
  }

 private:
  LogWriter() {
    std::thread([this] {
      for (;;) {
        {
          std::unique_lock<std::mutex> lock(mutex_);
          cv_.wait(lock, [this] { return !queue_.empty() || dropped_; });
        }
        Drain();
      }
    }).detach();
    std::atexit([] { LogWriter::Get().Drain(); });
  }
  std::mutex mutex_, write_mutex_;
  std::condition_variable cv_;
  std::vector<std::string> queue_;
  size_t dropped_ = 0;
};

void Log(const char* fmt, ...) {
  char buf[1024];
  va_list ap;
  va_start(ap, fmt);
  std::vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  std::string line = "[RP-NATIVE] ";
  line += buf;
  line += '\n';
  LogWriter::Get().Push(std::move(line));
}

void LogOnce(const std::string& key, const char* fmt, ...) {
  static std::unordered_set<std::string> seen;
  if (!seen.insert(key).second) return;
  char buf[512];
  va_list ap;
  va_start(ap, fmt);
  std::vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  Log("%s", buf);
}

int EnvInt(const char* name, int fallback) {
  const char* e = std::getenv(name);
  return (e && *e) ? std::atoi(e) : fallback;
}

// Staging: the largest textures are 1280x720 RGBA8 (3.6 MB); room for a few.
constexpr VkDeviceSize kStagingSize = 32ull << 20;
// A frame's vertices: ~450 sprites of 128 bytes.
constexpr VkDeviceSize kVertexSize = 4ull << 20;
constexpr uint32_t kMaxSetsPerFrame = 4096;
constexpr uint32_t kPushSize = 64;
constexpr int kMaxDumps = 40;

struct Buffer {
  VkBuffer buffer = VK_NULL_HANDLE;
  VkDeviceMemory memory = VK_NULL_HANDLE;
  uint8_t* map = nullptr;
  VkDeviceSize size = 0;
};

struct Image {
  VkImage image = VK_NULL_HANDLE;
  VkDeviceMemory memory = VK_NULL_HANDLE;
  VkImageView view = VK_NULL_HANDLE;
  VkFormat format = VK_FORMAT_UNDEFINED;
  uint32_t width = 0, height = 0;
  VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
  uint32_t surface = 0;  // render targets: the guest surface
};

struct TextureEntry {
  Image image;
  uint64_t content_hash = 0;
  uint64_t checked_frame = ~0ull;  // last frame its data was compared
  uint64_t used_frame = 0;         // last frame a draw sampled it
  uint32_t address = 0;            // guest memory it was uploaded from
  uint32_t data_bytes = 0;
};

uint64_t ImageBytes(const Image& im) { return uint64_t(im.width) * im.height * 4; }

struct PushBlock {
  float xform[4];
  float misc[4];
  float psc[8];
};
static_assert(sizeof(PushBlock) == kPushSize, "push block size");

// A quick hash of a few KB at the start, middle and end of a texture's data:
// notices the game loading another image into the same memory without
// hashing every texture every frame.
uint64_t SampleHash(const uint8_t* p, size_t n) {
  auto mix = [](uint64_t h, const uint8_t* q, size_t len) {
    for (size_t i = 0; i + 8 <= len; i += 8) {
      uint64_t w;
      std::memcpy(&w, q + i, 8);
      h = (h ^ w) * 0x100000001B3ull;
      h ^= h >> 29;
    }
    return h;
  };
  const size_t k = std::min<size_t>(2048, n / 3) & ~size_t(7);
  uint64_t h = 1469598103934665603ull ^ n;
  h = mix(h, p, k);
  h = mix(h, p + (n / 2 & ~size_t(7)), k);
  h = mix(h, p + ((n - k) & ~size_t(7)), k);
  return h;
}

VkBlendFactor XenosBlendFactor(uint32_t f) {
  switch (f) {
    case 0: return VK_BLEND_FACTOR_ZERO;
    case 1: return VK_BLEND_FACTOR_ONE;
    case 4: return VK_BLEND_FACTOR_SRC_COLOR;
    case 5: return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
    case 6: return VK_BLEND_FACTOR_SRC_ALPHA;
    case 7: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    case 8: return VK_BLEND_FACTOR_DST_COLOR;
    case 9: return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
    case 10: return VK_BLEND_FACTOR_DST_ALPHA;
    case 11: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
    case 12: return VK_BLEND_FACTOR_CONSTANT_COLOR;
    case 13: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
    case 14: return VK_BLEND_FACTOR_CONSTANT_ALPHA;
    case 15: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA;
    case 16: return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
    default: return VK_BLEND_FACTOR_ONE;
  }
}

VkBlendOp XenosBlendOp(uint32_t op) {
  switch (op) {
    case 1: return VK_BLEND_OP_SUBTRACT;
    case 2: return VK_BLEND_OP_MIN;
    case 3: return VK_BLEND_OP_MAX;
    case 4: return VK_BLEND_OP_REVERSE_SUBTRACT;
    default: return VK_BLEND_OP_ADD;
  }
}

// Xenos texture swizzle (3 bits per output: 0-3 source X/Y/Z/W, 4 zero,
// 5 one) as an image view mapping. The uploaded data holds X, Y, Z, W in
// the R, G, B, A bytes.
VkComponentMapping SwizzleMapping(uint32_t sw) {
  auto one = [](uint32_t s) {
    switch (s) {
      case 0: return VK_COMPONENT_SWIZZLE_R;
      case 1: return VK_COMPONENT_SWIZZLE_G;
      case 2: return VK_COMPONENT_SWIZZLE_B;
      case 3: return VK_COMPONENT_SWIZZLE_A;
      case 4: return VK_COMPONENT_SWIZZLE_ZERO;
      default: return VK_COMPONENT_SWIZZLE_ONE;
    }
  };
  return {one(sw & 7), one((sw >> 3) & 7), one((sw >> 6) & 7), one((sw >> 9) & 7)};
}


// Pixels a draw covers, summed over its triangles (overlaps count twice),
// clipped to the target only roughly (each triangle's area, positions
// clamped to the target).
double EstimatePixels(const DrawDesc& d, float tw, float th) {
  auto pos = [&](uint32_t i, float* xy) {
    float v[2];
    std::memcpy(v, d.vertices + size_t(i) * (d.stride / 4), sizeof(v));
    xy[0] = std::clamp(v[0] * d.xform[2] + d.xform[0], 0.0f, tw);
    xy[1] = std::clamp(v[1] * d.xform[3] + d.xform[1], 0.0f, th);
  };
  auto tri = [&](uint32_t a, uint32_t b, uint32_t c) {
    float pa[2], pb[2], pc[2];
    pos(a, pa);
    pos(b, pb);
    pos(c, pc);
    return 0.5 * std::fabs(double(pb[0] - pa[0]) * (pc[1] - pa[1]) -
                           double(pc[0] - pa[0]) * (pb[1] - pa[1]));
  };
  double sum = 0.0;
  const uint32_t n = d.vertex_count;
  if (d.topology == 4) {
    for (uint32_t i = 0; i + 2 < n; i += 3) sum += tri(i, i + 1, i + 2);
  } else if (d.topology == 5) {
    for (uint32_t i = 1; i + 1 < n; ++i) sum += tri(0, i, i + 1);
  } else {
    for (uint32_t i = 0; i + 2 < n; ++i) sum += tri(i, i + 1, i + 2);
  }
  return sum;
}

class VulkanRenderer final : public Renderer {
 public:
  bool Init(const ExternalDevice* external);

  void SetRenderTarget(uint32_t surface, uint32_t width, uint32_t height) override;
  void SetViewport(uint32_t x, uint32_t y, uint32_t w, uint32_t h) override;
  void Clear(uint32_t flags, uint32_t argb) override;
  void Draw(const DrawDesc& d) override;
  void Resolve(uint32_t dest_address, uint32_t dest_w, uint32_t dest_h, bool is_frame) override;
  void EndFrame(const PresentTarget* target) override;
  bool HasFrame() const override { return front_address_ != 0; }

 private:
  // The work behind Clear, Draw and Resolve; those hold the start of a frame
  // back first (see HoldOp).
  void ClearNow(uint32_t flags, uint32_t argb);
  void DrawNow(const DrawDesc& d);
  void ResolveNow(uint32_t dest_address, uint32_t dest_w, uint32_t dest_h, bool is_frame);
  // Skip-unchanged backdrop: in levels each frame starts by drawing the
  // backdrop, resolving it and blurring it twice with full-screen 13-sample
  // passes, the same every frame and far too slow for the Pi. The start of
  // a frame is held back until the blurs are done; when it is the same as
  // last time, a copy of the result replaces it.
  struct HeldOp {
    int type = 0;  // 0 clear, 1 draw, 2 resolve
    DrawDesc d;
    std::vector<uint32_t> verts;
    uint32_t vp[4] = {};
    uint32_t a = 0, b = 0, c = 0;  // clear: flags, argb; resolve: address, w, h
    bool frame = false;
  };
  void HoldOp(int type, const DrawDesc* d, uint32_t a, uint32_t b, uint32_t c, bool frame);
  void ReplayHeld();
  void DecideHeld();
  uint64_t HashHeld(bool vertices) const;
  bool CreateInstanceAndDevice();
  bool CreateFrameResources();
  bool CreatePipelineObjects();
  uint32_t FindMemoryType(uint32_t bits, VkMemoryPropertyFlags props);
  bool CreateBuffer(VkDeviceSize size, VkBufferUsageFlags usage, Buffer* out);
  bool CreateImage(uint32_t w, uint32_t h, VkFormat fmt, VkImageUsageFlags usage, Image* out,
                   const VkComponentMapping* mapping = nullptr);
  void DestroyImage(Image* im);
  VkShaderModule Module(const uint32_t* code, size_t bytes);
  VkPipeline GetPipeline(PixelShader ps, uint32_t topology, uint32_t blend);
  VkPipeline GetPresentPipeline(VkFormat format);
  void RecordPresent(const PresentTarget& t);
  void QueueSubmit(const VkSubmitInfo& si);

  void BeginCmd();
  void Submit(bool dump);
  void SubmitAndWaitIdle();
  void Flush();
  void WaitSlot(int i);
  void WaitOtherSlots();
  void UseSlot(int i);
  using Range = std::pair<VkDeviceSize, VkDeviceSize>;  // [begin, end)
  bool RingAlloc(const Buffer& buf, VkDeviceSize* head, bool vertex_ring, VkDeviceSize size,
                 VkDeviceSize align, VkDeviceSize* offset);
  bool StagingAlloc(VkDeviceSize size, VkDeviceSize* offset);
  void BeginRendering(const VkRect2D* area = nullptr, const VkClearColorValue* clear = nullptr);
  void EndRendering();
  VkRect2D TargetRect(uint32_t x, uint32_t y, uint32_t w, uint32_t h) const;
  static bool Contains(const VkRect2D& outer, const VkRect2D& inner);
  void Transition(Image& im, VkImageLayout layout);
  VkDescriptorSet TextureSet(const Image* im);

  Image* GetTexture(const TextureDesc& t);
  bool UploadTexture(const TextureDesc& t, TextureEntry& e);
  void EvictTexture(std::unordered_map<uint64_t, TextureEntry>::iterator it, const char* why);
  bool EvictLeastRecent(uint64_t keep_key);
  void EvictTextures(uint64_t keep_key, uint32_t address, uint32_t data_bytes, uint64_t incoming);

  VkInstance instance_ = VK_NULL_HANDLE;
  VkPhysicalDevice phys_ = VK_NULL_HANDLE;
  VkDevice device_ = VK_NULL_HANDLE;
  VkQueue queue_ = VK_NULL_HANDLE;  // own device only
  uint32_t queue_family_ = 0;
  bool external_ = false;
  ExternalDevice ext_;
  VkPhysicalDeviceMemoryProperties mem_props_{};
  PFN_vkCmdBeginRenderingKHR cmd_begin_rendering_ = nullptr;
  PFN_vkCmdEndRenderingKHR cmd_end_rendering_ = nullptr;

  struct Slot {
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    VkDescriptorPool desc_pool = VK_NULL_HANDLE;
    bool pending = false;
    VkQueryPool timestamps = VK_NULL_HANDLE;  // [0] start, [1] end
    bool timed = false;
    std::vector<Range> staging;
    std::vector<Range> vertices;
    // One descriptor set per texture image used in this slot's submission.
    std::unordered_map<VkImageView, VkDescriptorSet> sets;
  };
  static constexpr int kMaxSlots = 3;
  Slot slots_[kMaxSlots];
  int slot_count_ = 3;  // slots in use (REPIGGLE_NATIVE_SLOTS)
  int cur_ = 0;
  VkCommandPool cmd_pool_ = VK_NULL_HANDLE;
  VkCommandBuffer cmd_ = VK_NULL_HANDLE;
  VkFence fence_ = VK_NULL_HANDLE;
  VkDescriptorPool desc_pool_ = VK_NULL_HANDLE;
  Buffer staging_, vertices_, readback_;
  VkDeviceSize staging_head_ = 0, vertex_head_ = 0;
  bool cmd_open_ = false;

  // Statistics.
  uint64_t stat_passes_ = 0, stat_draws_ = 0, stat_submits_ = 0, stat_pipe_binds_ = 0;
  uint64_t stat_set_binds_ = 0;
  double stat_wait_ms_ = 0.0, stat_gpu_ms_ = 0.0, stat_upload_ms_ = 0.0;
  uint64_t stat_gpu_samples_ = 0, stat_uploads_ = 0, stat_upload_bytes_ = 0;
  uint64_t stat_copies_ = 0, stat_direct_ = 0;
  double stat_pixels_ = 0.0, stat_blended_pixels_ = 0.0;  // estimated pixels drawn
  uint64_t drawlist_frame_ = 0;
  int stats_frames_ = 0;
  float timestamp_period_ns_ = 0.0f;
  uint64_t timestamp_mask_ = ~0ull;
  std::chrono::steady_clock::time_point stat_t0_ = std::chrono::steady_clock::now();

  VkSampler sampler_ = VK_NULL_HANDLE;
  VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE;
  VkPipelineLayout layout_ = VK_NULL_HANDLE;
  VkShaderModule mod_sprite_vert_ = VK_NULL_HANDLE, mod_sprite_tex_ = VK_NULL_HANDLE,
                 mod_sprite_color_ = VK_NULL_HANDLE, mod_sprite_saturate_ = VK_NULL_HANDLE,
                 mod_sprite_texalpha_ = VK_NULL_HANDLE,
                 mod_sprite_blur16_ = VK_NULL_HANDLE, mod_sprite_gauss13_ = VK_NULL_HANDLE,
                 mod_present_vert_ = VK_NULL_HANDLE,
                 mod_present_frag_ = VK_NULL_HANDLE;
  std::unordered_map<uint32_t, VkPipeline> present_pipelines_;  // key: format
  std::unordered_map<uint64_t, VkPipeline> pipelines_;
  VkPipeline bound_pipe_ = VK_NULL_HANDLE;
  VkDescriptorSet bound_set_ = VK_NULL_HANDLE;
  bool vertices_bound_ = false;  // the vertex ring, at offset 0, in cmd_
  bool scissor_valid_ = false;   // last_scissor_ is set in cmd_
  VkRect2D last_scissor_{};
  // The last texture GetTexture returned (consecutive draws mostly share
  // one); cleared whenever an image could go away or a resolve could appear.
  uint64_t tex_cache_key_ = 0;
  uint32_t tex_cache_address_ = 0;
  Image* tex_cache_image_ = nullptr;
  bool push_valid_ = false;
  bool viewport_valid_ = false;  // set in the current pass
  PushBlock last_push_{};

  Image white_;
  std::unordered_map<uint64_t, TextureEntry> textures_;  // key: address, size, swizzle
  uint64_t e_key_ = 0;
  std::unordered_map<uint32_t, Image> resolved_;  // key: texture address
  std::unordered_map<uint32_t, Image> targets_;   // key: guest surface

  Image* rt_ = nullptr;
  bool rendering_ = false;
  VkRect2D pass_area_{};
  bool clear_load_ = true;
  bool direct_present_ = true;
  int present_filter_ = 0;
  Image* front_rt_ = nullptr;  // frame presented straight from a render target
  uint32_t front_w_ = 0, front_h_ = 0;
  std::unordered_set<uint32_t> sampled_resolves_;  // resolve addresses the game samples
  uint32_t vp_x_ = 0, vp_y_ = 0, vp_w_ = 1280, vp_h_ = 720;
  uint32_t front_address_ = 0;
  uint64_t frame_ = 0;
  int dumps_written_ = 0;
  int dump_every_ = 0;
  bool half_pixel_ = false;
  int debug_ = 0;
  bool skip_unchanged_ = true;
  bool half_backdrop_ = true;   // REPIGGLE_NATIVE_HALF_BACKDROP
  float scale_ = 1.0f;          // 0.5 while the backdrop is drawn at half resolution
  Image half_rt_;
  // The half-resolution backdrop, waiting to be drawn as the first thing in
  // the frame target's next pass (which then doesn't load the old contents).
  Image* underlay_ = nullptr;
  void ReplayHeldHalf();
  void FlushUnderlay() {
    if (underlay_) BeginRendering();
  }
  bool holding_ = false;
  int held_gauss_ = 0;
  std::vector<HeldOp> held_;
  Image bg_cache_;
  uint64_t bg_hash_ = 0, bg_struct_ = 0, bg_frame_ = 0;
  uint64_t backdrop_refresh_ = 0;  // REPIGGLE_NATIVE_BACKDROP_REFRESH
  bool bg_valid_ = false;
  uint32_t bg_surface_ = 0;
  uint64_t stat_bg_skips_ = 0;  // REPIGGLE_NATIVE_DEBUG: 1 no draws, 2 no textures, 3 no blending
  uint64_t texture_bytes_ = 0;
  uint64_t texture_budget_ = 0;
};

// ---------------------------------------------------------------------------
// Setup

bool VulkanRenderer::Init(const ExternalDevice* external) {
  dump_every_ = EnvInt("REPIGGLE_NATIVE_DUMP_EVERY", 0);
  half_pixel_ = EnvInt("REPIGGLE_NATIVE_HALF_PIXEL", 0) != 0;
  debug_ = EnvInt("REPIGGLE_NATIVE_DEBUG", 0);
  skip_unchanged_ = EnvInt("REPIGGLE_NATIVE_SKIP_UNCHANGED", 1) != 0;
  slot_count_ = std::clamp(EnvInt("REPIGGLE_NATIVE_SLOTS", 3), 2, kMaxSlots);
  half_backdrop_ = EnvInt("REPIGGLE_NATIVE_HALF_BACKDROP", 1) != 0;
  backdrop_refresh_ = uint64_t(std::max(0, EnvInt("REPIGGLE_NATIVE_BACKDROP_REFRESH", 2)));
  holding_ = skip_unchanged_;
  if (debug_) Log("debug mode %d (1 no draws, 2 no textures, 3 no blending)", debug_);
  if (external) {
    external_ = true;
    ext_ = *external;
    instance_ = ext_.instance;
    phys_ = ext_.physical_device;
    device_ = ext_.device;
    queue_family_ = ext_.queue_family;
    cmd_begin_rendering_ = ext_.cmd_begin_rendering;
    cmd_end_rendering_ = ext_.cmd_end_rendering;
    vkGetPhysicalDeviceMemoryProperties(phys_, &mem_props_);
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(phys_, &props);
    Log("using the SDK's Vulkan device: %s", props.deviceName);
  } else if (!CreateInstanceAndDevice()) {
    return false;
  }
  stats_frames_ = EnvInt("REPIGGLE_NATIVE_STATS_FRAMES", 0);
  drawlist_frame_ = uint64_t(std::max(0, EnvInt("REPIGGLE_NATIVE_DRAWLIST_FRAME", 0)));
  clear_load_ = EnvInt("REPIGGLE_NATIVE_CLEAR_LOAD", 1) != 0;
  direct_present_ = EnvInt("REPIGGLE_NATIVE_DIRECT_PRESENT", 1) != 0;
  present_filter_ = EnvInt("REPIGGLE_NATIVE_PRESENT_FILTER", 0);
  {
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(phys_, &props);
    uint32_t n = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(phys_, &n, nullptr);
    std::vector<VkQueueFamilyProperties> qf(n);
    vkGetPhysicalDeviceQueueFamilyProperties(phys_, &n, qf.data());
    const uint32_t bits = queue_family_ < n ? qf[queue_family_].timestampValidBits : 0;
    // GPU timestamps only on request: on the Pi's V3DV each one is a CPU job
    // that waits for the GPU to go idle, two pipeline drains per frame.
    if (bits && props.limits.timestampPeriod > 0.0f && EnvInt("REPIGGLE_NATIVE_GPU_TIME", 0)) {
      timestamp_period_ns_ = props.limits.timestampPeriod;
      timestamp_mask_ = bits >= 64 ? ~0ull : ((1ull << bits) - 1);
    }
  }
  if (!CreateFrameResources() || !CreatePipelineObjects()) return false;
  {
    const long pages = sysconf(_SC_PHYS_PAGES), page = sysconf(_SC_PAGESIZE);
    const uint64_t ram = pages > 0 && page > 0 ? uint64_t(pages) * uint64_t(page) : (2ull << 30);
    const int mb = EnvInt("REPIGGLE_NATIVE_TEX_BUDGET_MB", 0);
    texture_budget_ = mb > 0 ? uint64_t(mb) << 20 : std::max<uint64_t>(ram / 8, 64ull << 20);
  }
  Log("ready (%s; dump_every=%d half_pixel=%d texture_budget=%llu MB, output filter %s)",
      external_ ? "present mode: native frames go to the window"
                : "mirror mode: the SDK still renders the game",
      dump_every_, half_pixel_ ? 1 : 0, static_cast<unsigned long long>(texture_budget_ >> 20),
      present_filter_ == 1 ? "Catmull-Rom" : "bilinear");
  return true;
}

void VulkanRenderer::QueueSubmit(const VkSubmitInfo& si) {
  if (external_) {
    ext_.with_queue([&](VkQueue q) { vkQueueSubmit(q, 1, &si, fence_); });
  } else {
    vkQueueSubmit(queue_, 1, &si, fence_);
  }
}

bool VulkanRenderer::CreateInstanceAndDevice() {
  VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
  app.pApplicationName = "RePiGgle";
  app.apiVersion = VK_API_VERSION_1_3;
  VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
  ici.pApplicationInfo = &app;
  if (vkCreateInstance(&ici, nullptr, &instance_) != VK_SUCCESS) {
    Log("vkCreateInstance failed");
    return false;
  }
  uint32_t n = 0;
  vkEnumeratePhysicalDevices(instance_, &n, nullptr);
  std::vector<VkPhysicalDevice> devs(n);
  vkEnumeratePhysicalDevices(instance_, &n, devs.data());
  int best_score = -1;
  for (VkPhysicalDevice d : devs) {
    VkPhysicalDeviceProperties p;
    vkGetPhysicalDeviceProperties(d, &p);
    int score = p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU     ? 3
                : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 2
                : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU            ? 0
                                                                         : 1;
    if (score > best_score) {
      best_score = score;
      phys_ = d;
    }
  }
  if (!phys_) {
    Log("no Vulkan device");
    return false;
  }
  VkPhysicalDeviceProperties props;
  vkGetPhysicalDeviceProperties(phys_, &props);
  vkGetPhysicalDeviceMemoryProperties(phys_, &mem_props_);

  uint32_t qn = 0;
  vkGetPhysicalDeviceQueueFamilyProperties(phys_, &qn, nullptr);
  std::vector<VkQueueFamilyProperties> qf(qn);
  vkGetPhysicalDeviceQueueFamilyProperties(phys_, &qn, qf.data());
  bool found = false;
  for (uint32_t i = 0; i < qn; ++i) {
    if (qf[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
      queue_family_ = i;
      found = true;
      break;
    }
  }
  if (!found) {
    Log("no graphics queue");
    return false;
  }

  // Dynamic rendering: core in 1.3, otherwise VK_KHR_dynamic_rendering.
  std::vector<const char*> exts;
  const bool core13 = props.apiVersion >= VK_API_VERSION_1_3;
  if (!core13) {
    uint32_t en = 0;
    vkEnumerateDeviceExtensionProperties(phys_, nullptr, &en, nullptr);
    std::vector<VkExtensionProperties> ep(en);
    vkEnumerateDeviceExtensionProperties(phys_, nullptr, &en, ep.data());
    auto has = [&](const char* name) {
      for (auto& e : ep) {
        if (std::strcmp(e.extensionName, name) == 0) return true;
      }
      return false;
    };
    for (const char* e : {VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME,
                          VK_KHR_DEPTH_STENCIL_RESOLVE_EXTENSION_NAME,
                          VK_KHR_CREATE_RENDERPASS_2_EXTENSION_NAME,
                          VK_KHR_MULTIVIEW_EXTENSION_NAME, VK_KHR_MAINTENANCE_2_EXTENSION_NAME}) {
      if (has(e)) exts.push_back(e);
    }
    if (!has(VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME)) {
      Log("device lacks dynamic rendering");
      return false;
    }
  }
  VkPhysicalDeviceDynamicRenderingFeaturesKHR dyn{
      VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES_KHR};
  dyn.dynamicRendering = VK_TRUE;
  VkPhysicalDeviceFeatures feats{};

  float prio = 1.0f;
  VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
  qci.queueFamilyIndex = queue_family_;
  qci.queueCount = 1;
  qci.pQueuePriorities = &prio;
  VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
  dci.pNext = &dyn;
  dci.queueCreateInfoCount = 1;
  dci.pQueueCreateInfos = &qci;
  dci.enabledExtensionCount = uint32_t(exts.size());
  dci.ppEnabledExtensionNames = exts.data();
  dci.pEnabledFeatures = &feats;
  if (vkCreateDevice(phys_, &dci, nullptr, &device_) != VK_SUCCESS) {
    Log("vkCreateDevice failed");
    return false;
  }
  vkGetDeviceQueue(device_, queue_family_, 0, &queue_);
  cmd_begin_rendering_ = reinterpret_cast<PFN_vkCmdBeginRenderingKHR>(
      vkGetDeviceProcAddr(device_, core13 ? "vkCmdBeginRendering" : "vkCmdBeginRenderingKHR"));
  cmd_end_rendering_ = reinterpret_cast<PFN_vkCmdEndRenderingKHR>(
      vkGetDeviceProcAddr(device_, core13 ? "vkCmdEndRendering" : "vkCmdEndRenderingKHR"));
  if (!cmd_begin_rendering_ || !cmd_end_rendering_) {
    Log("dynamic rendering entry points missing");
    return false;
  }
  Log("device: %s (Vulkan %u.%u)", props.deviceName, VK_API_VERSION_MAJOR(props.apiVersion),
      VK_API_VERSION_MINOR(props.apiVersion));
  return true;
}

uint32_t VulkanRenderer::FindMemoryType(uint32_t bits, VkMemoryPropertyFlags props) {
  for (uint32_t i = 0; i < mem_props_.memoryTypeCount; ++i) {
    if ((bits & (1u << i)) && (mem_props_.memoryTypes[i].propertyFlags & props) == props) {
      return i;
    }
  }
  return UINT32_MAX;
}

bool VulkanRenderer::CreateBuffer(VkDeviceSize size, VkBufferUsageFlags usage, Buffer* out) {
  VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
  bci.size = size;
  bci.usage = usage;
  if (vkCreateBuffer(device_, &bci, nullptr, &out->buffer) != VK_SUCCESS) return false;
  VkMemoryRequirements req;
  vkGetBufferMemoryRequirements(device_, out->buffer, &req);
  VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  mai.allocationSize = req.size;
  mai.memoryTypeIndex = FindMemoryType(
      req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
  if (mai.memoryTypeIndex == UINT32_MAX) return false;
  if (vkAllocateMemory(device_, &mai, nullptr, &out->memory) != VK_SUCCESS) return false;
  vkBindBufferMemory(device_, out->buffer, out->memory, 0);
  void* p = nullptr;
  if (vkMapMemory(device_, out->memory, 0, size, 0, &p) != VK_SUCCESS) return false;
  out->map = static_cast<uint8_t*>(p);
  out->size = size;
  return true;
}

bool VulkanRenderer::CreateImage(uint32_t w, uint32_t h, VkFormat fmt, VkImageUsageFlags usage,
                                 Image* out, const VkComponentMapping* mapping) {
  VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  ici.imageType = VK_IMAGE_TYPE_2D;
  ici.format = fmt;
  ici.extent = {w, h, 1};
  ici.mipLevels = 1;
  ici.arrayLayers = 1;
  ici.samples = VK_SAMPLE_COUNT_1_BIT;
  ici.tiling = VK_IMAGE_TILING_OPTIMAL;
  ici.usage = usage;
  ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  if (vkCreateImage(device_, &ici, nullptr, &out->image) != VK_SUCCESS) return false;
  VkMemoryRequirements req;
  vkGetImageMemoryRequirements(device_, out->image, &req);
  VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  mai.allocationSize = req.size;
  mai.memoryTypeIndex = FindMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
  if (mai.memoryTypeIndex == UINT32_MAX) mai.memoryTypeIndex = FindMemoryType(req.memoryTypeBits, 0);
  if (vkAllocateMemory(device_, &mai, nullptr, &out->memory) != VK_SUCCESS) return false;
  vkBindImageMemory(device_, out->image, out->memory, 0);
  VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
  vci.image = out->image;
  vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
  vci.format = fmt;
  if (mapping) vci.components = *mapping;
  vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  if (vkCreateImageView(device_, &vci, nullptr, &out->view) != VK_SUCCESS) return false;
  out->format = fmt;
  out->width = w;
  out->height = h;
  out->layout = VK_IMAGE_LAYOUT_UNDEFINED;
  return true;
}

void VulkanRenderer::DestroyImage(Image* im) {
  if (im->view) vkDestroyImageView(device_, im->view, nullptr);
  if (im->image) vkDestroyImage(device_, im->image, nullptr);
  if (im->memory) vkFreeMemory(device_, im->memory, nullptr);
  *im = Image{};
}

bool VulkanRenderer::CreateFrameResources() {
  VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
  pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
  pci.queueFamilyIndex = queue_family_;
  if (vkCreateCommandPool(device_, &pci, nullptr, &cmd_pool_) != VK_SUCCESS) return false;
  VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
  cai.commandPool = cmd_pool_;
  cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
  cai.commandBufferCount = 1;
  VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
  VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kMaxSetsPerFrame};
  VkDescriptorPoolCreateInfo dpi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
  dpi.maxSets = kMaxSetsPerFrame;
  dpi.poolSizeCount = 1;
  dpi.pPoolSizes = &ps;
  VkQueryPoolCreateInfo qci{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
  qci.queryType = VK_QUERY_TYPE_TIMESTAMP;
  qci.queryCount = 2;
  for (Slot& sl : slots_) {
    if (timestamp_period_ns_ > 0.0f &&
        vkCreateQueryPool(device_, &qci, nullptr, &sl.timestamps) != VK_SUCCESS) {
      sl.timestamps = VK_NULL_HANDLE;
    }
    if (vkAllocateCommandBuffers(device_, &cai, &sl.cmd) != VK_SUCCESS ||
        vkCreateFence(device_, &fci, nullptr, &sl.fence) != VK_SUCCESS ||
        vkCreateDescriptorPool(device_, &dpi, nullptr, &sl.desc_pool) != VK_SUCCESS) {
      return false;
    }
  }
  UseSlot(0);
  if (!CreateBuffer(kStagingSize, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &staging_) ||
      !CreateBuffer(kVertexSize, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, &vertices_)) {
    Log("buffer allocation failed");
    return false;
  }
  // 1x1 white: the texture of colour-only draws, and the fallback.
  if (!CreateImage(1, 1, VK_FORMAT_R8G8B8A8_UNORM,
                   VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, &white_)) {
    return false;
  }
  BeginCmd();
  Transition(white_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
  VkClearColorValue c{};
  c.float32[0] = c.float32[1] = c.float32[2] = c.float32[3] = 1.0f;
  VkImageSubresourceRange r{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  vkCmdClearColorImage(cmd_, white_.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &c, 1, &r);
  Transition(white_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  Submit(false);
  return true;
}

VkShaderModule VulkanRenderer::Module(const uint32_t* code, size_t bytes) {
  VkShaderModuleCreateInfo mci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
  mci.codeSize = bytes;
  mci.pCode = code;
  VkShaderModule m = VK_NULL_HANDLE;
  vkCreateShaderModule(device_, &mci, nullptr, &m);
  return m;
}

bool VulkanRenderer::CreatePipelineObjects() {
  VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
  sci.magFilter = sci.minFilter = VK_FILTER_LINEAR;
  sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
  sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  sci.maxLod = 0.0f;
  if (vkCreateSampler(device_, &sci, nullptr, &sampler_) != VK_SUCCESS) return false;

  VkDescriptorSetLayoutBinding b{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1,
                                 VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
  VkDescriptorSetLayoutCreateInfo lci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
  lci.bindingCount = 1;
  lci.pBindings = &b;
  if (vkCreateDescriptorSetLayout(device_, &lci, nullptr, &set_layout_) != VK_SUCCESS) return false;
  VkPushConstantRange pr{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, kPushSize};
  VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
  plci.setLayoutCount = 1;
  plci.pSetLayouts = &set_layout_;
  plci.pushConstantRangeCount = 1;
  plci.pPushConstantRanges = &pr;
  if (vkCreatePipelineLayout(device_, &plci, nullptr, &layout_) != VK_SUCCESS) return false;

  mod_sprite_vert_ = Module(spv_sprite_vert, sizeof(spv_sprite_vert));
  mod_sprite_tex_ = Module(spv_sprite_tex_frag, sizeof(spv_sprite_tex_frag));
  mod_sprite_color_ = Module(spv_sprite_color_frag, sizeof(spv_sprite_color_frag));
  mod_sprite_saturate_ = Module(spv_sprite_saturate_frag, sizeof(spv_sprite_saturate_frag));
  mod_sprite_texalpha_ = Module(spv_sprite_texalpha_frag, sizeof(spv_sprite_texalpha_frag));
  mod_sprite_blur16_ = Module(spv_sprite_blur16_frag, sizeof(spv_sprite_blur16_frag));
  mod_sprite_gauss13_ = Module(spv_sprite_gauss13_frag, sizeof(spv_sprite_gauss13_frag));
  mod_present_vert_ = Module(spv_present_vert, sizeof(spv_present_vert));
  mod_present_frag_ = Module(spv_present_frag, sizeof(spv_present_frag));
  return mod_sprite_vert_ && mod_sprite_tex_ && mod_sprite_color_ && mod_sprite_saturate_ &&
         mod_sprite_texalpha_ &&
         mod_sprite_blur16_ && mod_sprite_gauss13_ && mod_present_vert_ &&
         mod_present_frag_;
}

VkPipeline VulkanRenderer::GetPipeline(PixelShader ps, uint32_t topology, uint32_t blend) {
  const uint64_t key = (uint64_t(ps) << 56) | (uint64_t(topology & 0xFF) << 48) | blend;
  auto it = pipelines_.find(key);
  if (it != pipelines_.end()) return it->second;

  VkPipelineShaderStageCreateInfo stages[2]{};
  stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
               VK_SHADER_STAGE_VERTEX_BIT, mod_sprite_vert_, "main", nullptr};
  VkShaderModule frag = mod_sprite_tex_;
  switch (ps) {
    case PixelShader::kColor: frag = mod_sprite_color_; break;
    case PixelShader::kSaturate: frag = mod_sprite_saturate_; break;
    case PixelShader::kTexAlpha: frag = mod_sprite_texalpha_; break;
    case PixelShader::kBlur16: frag = mod_sprite_blur16_; break;
    case PixelShader::kGauss13: frag = mod_sprite_gauss13_; break;
    default: break;
  }
  stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
               VK_SHADER_STAGE_FRAGMENT_BIT, frag, "main", nullptr};

  // x, y at 0; ARGB at 16; u, v at 20.
  VkVertexInputBindingDescription vb{0, 32u, VK_VERTEX_INPUT_RATE_VERTEX};
  VkVertexInputAttributeDescription va[3] = {{0, 0, VK_FORMAT_R32G32_SFLOAT, 0},
                                             {1, 0, VK_FORMAT_R32_UINT, 16},
                                             {2, 0, VK_FORMAT_R32G32_SFLOAT, 20}};
  VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
  vi.vertexBindingDescriptionCount = 1;
  vi.pVertexBindingDescriptions = &vb;
  vi.vertexAttributeDescriptionCount = 3;
  vi.pVertexAttributeDescriptions = va;

  VkPipelineInputAssemblyStateCreateInfo ia{
      VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
  ia.topology = topology == 6   ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP
                : topology == 5 ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN
                                : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

  VkPipelineViewportStateCreateInfo vps{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
  vps.viewportCount = 1;
  vps.scissorCount = 1;
  VkPipelineRasterizationStateCreateInfo rs{
      VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
  rs.polygonMode = VK_POLYGON_MODE_FILL;
  rs.cullMode = VK_CULL_MODE_NONE;
  rs.frontFace = VK_FRONT_FACE_CLOCKWISE;
  rs.lineWidth = 1.0f;
  VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
  ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

  // RB_BLENDCONTROL: colour src 0-4, op 5-7, dest 8-12; alpha src 16-20,
  // op 21-23, dest 24-28.
  VkPipelineColorBlendAttachmentState ba{};
  ba.srcColorBlendFactor = XenosBlendFactor(blend & 0x1F);
  ba.colorBlendOp = XenosBlendOp((blend >> 5) & 7);
  ba.dstColorBlendFactor = XenosBlendFactor((blend >> 8) & 0x1F);
  ba.srcAlphaBlendFactor = XenosBlendFactor((blend >> 16) & 0x1F);
  ba.alphaBlendOp = XenosBlendOp((blend >> 21) & 7);
  ba.dstAlphaBlendFactor = XenosBlendFactor((blend >> 24) & 0x1F);
  const bool opaque = ba.srcColorBlendFactor == VK_BLEND_FACTOR_ONE &&
                      ba.dstColorBlendFactor == VK_BLEND_FACTOR_ZERO &&
                      ba.colorBlendOp == VK_BLEND_OP_ADD &&
                      ba.srcAlphaBlendFactor == VK_BLEND_FACTOR_ONE &&
                      ba.dstAlphaBlendFactor == VK_BLEND_FACTOR_ZERO &&
                      ba.alphaBlendOp == VK_BLEND_OP_ADD;
  ba.blendEnable = opaque ? VK_FALSE : VK_TRUE;
  ba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                      VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
  VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
  cb.attachmentCount = 1;
  cb.pAttachments = &ba;

  VkDynamicState dyn_states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
  VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
  ds.dynamicStateCount = 2;
  ds.pDynamicStates = dyn_states;

  VkFormat color_fmt = VK_FORMAT_R8G8B8A8_UNORM;
  VkPipelineRenderingCreateInfoKHR rci{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO_KHR};
  rci.colorAttachmentCount = 1;
  rci.pColorAttachmentFormats = &color_fmt;

  VkGraphicsPipelineCreateInfo gpci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
  gpci.pNext = &rci;
  gpci.stageCount = 2;
  gpci.pStages = stages;
  gpci.pVertexInputState = &vi;
  gpci.pInputAssemblyState = &ia;
  gpci.pViewportState = &vps;
  gpci.pRasterizationState = &rs;
  gpci.pMultisampleState = &ms;
  gpci.pColorBlendState = &cb;
  gpci.pDynamicState = &ds;
  gpci.layout = layout_;
  VkPipeline p = VK_NULL_HANDLE;
  if (vkCreateGraphicsPipelines(device_, VK_NULL_HANDLE, 1, &gpci, nullptr, &p) != VK_SUCCESS) {
    LogOnce("pipeline-fail", "pipeline creation failed (ps=%d topology=%u blend=%08X)", int(ps),
            topology, blend);
  } else {
    Log("pipeline: ps=%d topology=%u blend=%08X (%zu total)", int(ps), topology, blend,
        pipelines_.size() + 1);
  }
  pipelines_[key] = p;
  return p;
}

// ---------------------------------------------------------------------------
// Command flow

void VulkanRenderer::BeginCmd() {
  if (cmd_open_) return;
  VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  vkBeginCommandBuffer(cmd_, &bi);
  Slot& sl = slots_[cur_];
  sl.timed = false;
  if (sl.timestamps) {
    vkCmdResetQueryPool(cmd_, sl.timestamps, 0, 2);
    vkCmdWriteTimestamp(cmd_, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, sl.timestamps, 0);
    sl.timed = true;
  }
  cmd_open_ = true;
  bound_pipe_ = VK_NULL_HANDLE;
  bound_set_ = VK_NULL_HANDLE;
  vertices_bound_ = false;
  scissor_valid_ = false;
  push_valid_ = false;
}

void VulkanRenderer::Submit(bool dump) {
  if (!cmd_open_) return;
  EndRendering();
  Image* front = nullptr;
  uint32_t fw = 0, fh = 0;
  if (dump) {
    if (front_rt_ && front_rt_->image) {
      front = front_rt_;
      fw = front_w_;
      fh = front_h_;
    } else if (auto it = resolved_.find(front_address_); it != resolved_.end()) {
      front = &it->second;
      fw = front->width;
      fh = front->height;
    }
    const VkDeviceSize need = VkDeviceSize(fw) * fh * 4;
    if (front && readback_.size < need) {
      if (readback_.buffer) {
        vkUnmapMemory(device_, readback_.memory);
        vkDestroyBuffer(device_, readback_.buffer, nullptr);
        vkFreeMemory(device_, readback_.memory, nullptr);
        readback_ = Buffer{};
      }
      if (!CreateBuffer(need, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &readback_)) front = nullptr;
    }
    if (front && fw && fh) {
      Transition(*front, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
      VkBufferImageCopy r{};
      r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
      r.imageExtent = {fw, fh, 1};
      vkCmdCopyImageToBuffer(cmd_, front->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                             readback_.buffer, 1, &r);
      Transition(*front, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    } else {
      front = nullptr;
    }
  }
  if (slots_[cur_].timed) {
    vkCmdWriteTimestamp(cmd_, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, slots_[cur_].timestamps, 1);
  }
  vkEndCommandBuffer(cmd_);
  VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  si.commandBufferCount = 1;
  si.pCommandBuffers = &cmd_;
  QueueSubmit(si);
  ++stat_submits_;
  slots_[cur_].pending = true;
  cmd_open_ = false;
  if (front) WaitSlot(cur_);
  UseSlot((cur_ + 1) % slot_count_);
  WaitSlot(cur_);

  if (front) {
    char name[64];
    std::snprintf(name, sizeof(name), "repiggle_native-f%06llu.ppm",
                  static_cast<unsigned long long>(frame_));
    if (FILE* f = std::fopen(name, "wb")) {
      std::fprintf(f, "P6\n%u %u\n255\n", fw, fh);
      std::vector<uint8_t> row(size_t(fw) * 3);
      for (uint32_t y = 0; y < fh; ++y) {
        for (uint32_t x = 0; x < fw; ++x) {
          const uint8_t* p = readback_.map + (size_t(y) * fw + x) * 4;
          row[x * 3 + 0] = p[0];
          row[x * 3 + 1] = p[1];
          row[x * 3 + 2] = p[2];
        }
        std::fwrite(row.data(), 1, row.size(), f);
      }
      std::fclose(f);
      ++dumps_written_;
      Log("wrote %s", name);
    }
  }
}

void VulkanRenderer::UseSlot(int i) {
  cur_ = i;
  cmd_ = slots_[i].cmd;
  fence_ = slots_[i].fence;
  desc_pool_ = slots_[i].desc_pool;
}

void VulkanRenderer::WaitSlot(int i) {
  Slot& sl = slots_[i];
  if (!sl.pending) return;
  const auto t0 = std::chrono::steady_clock::now();
  vkWaitForFences(device_, 1, &sl.fence, VK_TRUE, UINT64_MAX);
  stat_wait_ms_ +=
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  if (sl.timed) {
    uint64_t ts[2] = {};
    if (vkGetQueryPoolResults(device_, sl.timestamps, 0, 2, sizeof(ts), ts, sizeof(uint64_t),
                              VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
      stat_gpu_ms_ += double((ts[1] - ts[0]) & timestamp_mask_) * timestamp_period_ns_ * 1e-6;
      ++stat_gpu_samples_;
    }
  }
  vkResetFences(device_, 1, &sl.fence);
  vkResetCommandBuffer(sl.cmd, 0);
  vkResetDescriptorPool(device_, sl.desc_pool, 0);
  sl.sets.clear();
  sl.staging.clear();
  sl.vertices.clear();
  sl.pending = false;
}

void VulkanRenderer::WaitOtherSlots() {
  for (int i = 0; i < slot_count_; ++i) {
    if (i != cur_) WaitSlot(i);
  }
}

void VulkanRenderer::SubmitAndWaitIdle() {
  Submit(false);
  WaitOtherSlots();
}

bool VulkanRenderer::RingAlloc(const Buffer& buf, VkDeviceSize* head, bool vertex_ring,
                               VkDeviceSize size, VkDeviceSize align, VkDeviceSize* offset) {
  if (size > buf.size) return false;
  VkDeviceSize o = (*head + align - 1) / align * align;
  if (o + size > buf.size) o = 0;  // wrap
  auto overlaps = [&](const std::vector<Range>& rs) {
    for (const Range& r : rs) {
      if (o < r.second && r.first < o + size) return true;
    }
    return false;
  };
  auto ranges = [&](Slot& sl) -> std::vector<Range>& {
    return vertex_ring ? sl.vertices : sl.staging;
  };
  std::vector<Range>& own = ranges(slots_[cur_]);
  if (overlaps(own)) return false;
  for (int i = 0; i < slot_count_; ++i) {
    if (i != cur_ && slots_[i].pending && overlaps(ranges(slots_[i]))) WaitSlot(i);
  }
  if (!own.empty() && own.back().second <= o && o - own.back().second < align) {
    own.back().second = o + size;
  } else {
    own.push_back({o, o + size});
  }
  *head = o + size;
  *offset = o;
  return true;
}

void VulkanRenderer::Flush() {
  // Out of staging, vertex or descriptor space: finish what's recorded and
  // carry on in a fresh command buffer (render targets keep their contents).
  Submit(false);
  BeginCmd();
}

bool VulkanRenderer::StagingAlloc(VkDeviceSize size, VkDeviceSize* offset) {
  if (size > staging_.size) return false;
  if (RingAlloc(staging_, &staging_head_, false, size, 16, offset)) return true;
  Flush();
  return RingAlloc(staging_, &staging_head_, false, size, 16, offset);
}

void VulkanRenderer::Transition(Image& im, VkImageLayout layout) {
  if (im.layout == layout) return;
  VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
  b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
  b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
  b.oldLayout = im.layout;
  b.newLayout = layout;
  b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  b.image = im.image;
  b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  vkCmdPipelineBarrier(cmd_, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                       VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
  im.layout = layout;
}

VkRect2D VulkanRenderer::TargetRect(uint32_t x, uint32_t y, uint32_t w, uint32_t h) const {
  if (scale_ != 1.0f) {
    const uint32_t x1 = uint32_t(std::ceil(std::min(double(x) + w, 1e9) * scale_));
    const uint32_t y1 = uint32_t(std::ceil(std::min(double(y) + h, 1e9) * scale_));
    x = uint32_t(x * scale_);
    y = uint32_t(y * scale_);
    w = x1 - x;
    h = y1 - y;
  }
  const uint32_t cx = std::min(x, rt_->width), cy = std::min(y, rt_->height);
  return {{int32_t(cx), int32_t(cy)}, {std::min(w, rt_->width - cx), std::min(h, rt_->height - cy)}};
}

bool VulkanRenderer::Contains(const VkRect2D& o, const VkRect2D& i) {
  return i.offset.x >= o.offset.x && i.offset.y >= o.offset.y &&
         i.offset.x + int64_t(i.extent.width) <= o.offset.x + int64_t(o.extent.width) &&
         i.offset.y + int64_t(i.extent.height) <= o.offset.y + int64_t(o.extent.height);
}

void VulkanRenderer::BeginRendering(const VkRect2D* area, const VkClearColorValue* clear) {
  if (rendering_ || !rt_) return;
  BeginCmd();
  Image* under = (underlay_ && rt_ != underlay_) ? underlay_ : nullptr;
  underlay_ = nullptr;
  VkDescriptorSet under_set = VK_NULL_HANDLE;
  VkPipeline under_pipe = VK_NULL_HANDLE;
  VkRect2D clear_rect{};
  if (under) {
    if (clear) {
      // The backdrop covers the target: draw it, then clear the asked-for area.
      clear_rect = area ? *area : VkRect2D{{0, 0}, {rt_->width, rt_->height}};
      area = nullptr;
    }
    Transition(*under, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    under_pipe = GetPresentPipeline(VK_FORMAT_R8G8B8A8_UNORM);
    under_set = TextureSet(under);
    if (!under_set) {
      Flush();
      under_set = TextureSet(under);
    }
  }
  const VkClearColorValue* load_clear = under ? nullptr : clear;
  Transition(*rt_, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
  VkRenderingAttachmentInfoKHR ca{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO_KHR};
  ca.imageView = rt_->view;
  ca.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  ca.loadOp = load_clear ? VK_ATTACHMENT_LOAD_OP_CLEAR
             : (under && under_pipe && under_set) ? VK_ATTACHMENT_LOAD_OP_DONT_CARE
                                                  : VK_ATTACHMENT_LOAD_OP_LOAD;
  if (load_clear) ca.clearValue.color = *load_clear;
  ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
  VkRenderingInfoKHR ri{VK_STRUCTURE_TYPE_RENDERING_INFO_KHR};
  pass_area_ = area ? *area : VkRect2D{{0, 0}, {rt_->width, rt_->height}};
  ri.renderArea = pass_area_;
  ri.layerCount = 1;
  ri.colorAttachmentCount = 1;
  ri.pColorAttachments = &ca;
  cmd_begin_rendering_(cmd_, &ri);
  rendering_ = true;
  viewport_valid_ = false;
  scissor_valid_ = false;
  bound_pipe_ = VK_NULL_HANDLE;
  bound_set_ = VK_NULL_HANDLE;
  push_valid_ = false;
  ++stat_passes_;
  if (under && under_pipe && under_set) {
    const float push[4] = {1.0f, 1.0f, 0.0f, 0.0f};  // whole image, bilinear
    vkCmdBindPipeline(cmd_, VK_PIPELINE_BIND_POINT_GRAPHICS, under_pipe);
    vkCmdBindDescriptorSets(cmd_, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &under_set, 0,
                            nullptr);
    vkCmdPushConstants(cmd_, layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                       sizeof(push), push);
    VkViewport vp{0.0f, 0.0f, float(rt_->width), float(rt_->height), 0.0f, 1.0f};
    vkCmdSetViewport(cmd_, 0, 1, &vp);
    VkRect2D sc{{0, 0}, {rt_->width, rt_->height}};
    vkCmdSetScissor(cmd_, 0, 1, &sc);
    vkCmdDraw(cmd_, 3, 1, 0, 0);
    if (clear) {
      VkClearAttachment cl{};
      cl.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
      cl.clearValue.color = *clear;
      VkClearRect r{};
      r.rect = clear_rect;
      r.layerCount = 1;
      vkCmdClearAttachments(cmd_, 1, &cl, 1, &r);
    }
  }
}

void VulkanRenderer::EndRendering() {
  if (!rendering_) return;
  cmd_end_rendering_(cmd_);
  rendering_ = false;
}

// ---------------------------------------------------------------------------
// Textures

bool VulkanRenderer::UploadTexture(const TextureDesc& t, TextureEntry& e) {
  if (!t.host || !t.width || !t.height) return false;
  if (t.tiled) {
    LogOnce("tiled", "texture %08X (%ux%u) is tiled; untiling isn't implemented, so it will "
            "look wrong", t.address, t.width, t.height);
  }
  const uint32_t dst_row = t.width * 4;
  const uint32_t src_row = std::max(t.pitch_texels, t.width) * TexelBytes(t.format);
  if (e.image.image && (e.image.width != t.width || e.image.height != t.height)) {
    EndRendering();
    SubmitAndWaitIdle();
    BeginCmd();
    texture_bytes_ -= ImageBytes(e.image);
    DestroyImage(&e.image);
  }
  if (!e.image.image) {
    const VkComponentMapping map = SwizzleMapping(t.swizzle);
    const VkImageUsageFlags usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    bool created = CreateImage(t.width, t.height, VK_FORMAT_R8G8B8A8_UNORM, usage, &e.image, &map);
    while (!created) {
      DestroyImage(&e.image);
      if (!EvictLeastRecent(e_key_)) break;
      created = CreateImage(t.width, t.height, VK_FORMAT_R8G8B8A8_UNORM, usage, &e.image, &map);
    }
    if (!created) {
      DestroyImage(&e.image);
      LogOnce("teximg", "texture image creation failed (%ux%u, %.0f MB of textures)", t.width,
              t.height, double(texture_bytes_) / (1024.0 * 1024.0));
      return false;
    }
    texture_bytes_ += ImageBytes(e.image);
  }
  const VkDeviceSize bytes = VkDeviceSize(dst_row) * t.height;
  EndRendering();
  VkDeviceSize off;
  if (!StagingAlloc(bytes, &off)) {
    LogOnce("staging", "texture too large for staging (%llu bytes)",
            static_cast<unsigned long long>(bytes));
    return false;
  }
  // The data as the GPU would fetch it: endian 0 as stored, 1 bytes swapped
  // in 16-bit units, 2 in 32-bit units (Peggle's), 3 16-bit halves swapped.
  uint8_t* dst = staging_.map + off;
  // k_8: each texel's byte, after the endian swap (which moves bytes within
  // 32-bit words), in all four channels; the swizzle picks the one it reads.
  const uint32_t byte_xor = t.endian == 2 ? 3 : t.endian == 1 ? 1 : t.endian == 3 ? 2 : 0;
  for (uint32_t y = 0; t.format == kFmt8 && y < t.height; ++y) {
    const uint8_t* s = t.host + size_t(y) * src_row;
    uint8_t* d = dst + size_t(y) * dst_row;
    for (uint32_t x = 0; x < t.width; ++x) {
      const uint8_t v = s[x ^ byte_xor];
      d[4 * x] = d[4 * x + 1] = d[4 * x + 2] = d[4 * x + 3] = v;
    }
  }
  for (uint32_t y = 0; t.format == kFmt8888 && y < t.height; ++y) {
    const uint8_t* s = t.host + size_t(y) * src_row;
    uint8_t* d = dst + size_t(y) * dst_row;
    switch (t.endian) {
      case 2:
        for (uint32_t x = 0; x < dst_row; x += 4) {
          uint32_t w;
          std::memcpy(&w, s + x, 4);
          w = __builtin_bswap32(w);
          std::memcpy(d + x, &w, 4);
        }
        break;
      case 1:
        for (uint32_t x = 0; x < dst_row; x += 2) {
          d[x] = s[x + 1];
          d[x + 1] = s[x];
        }
        break;
      case 3:
        for (uint32_t x = 0; x < dst_row; x += 4) {
          d[x] = s[x + 2];
          d[x + 1] = s[x + 3];
          d[x + 2] = s[x];
          d[x + 3] = s[x + 1];
        }
        break;
      default:
        std::memcpy(d, s, dst_row);
        break;
    }
  }
  BeginCmd();
  Transition(e.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
  VkBufferImageCopy r{};
  r.bufferOffset = off;
  r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  r.imageExtent = {t.width, t.height, 1};
  vkCmdCopyBufferToImage(cmd_, staging_.buffer, e.image.image,
                         VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r);
  Transition(e.image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  return true;
}

void VulkanRenderer::EvictTexture(std::unordered_map<uint64_t, TextureEntry>::iterator it,
                                  const char* why) {
  TextureEntry& v = it->second;
  // Not drawn in the frame being recorded, but the previous frame's
  // submission may still be sampling it.
  WaitOtherSlots();
  for (Slot& sl : slots_) sl.sets.erase(v.image.view);
  texture_bytes_ -= ImageBytes(v.image);
  Log("texture %08X %ux%u freed (%s; %.0f MB of textures)", v.address, v.image.width,
      v.image.height, why, double(texture_bytes_) / (1024.0 * 1024.0));
  DestroyImage(&v.image);
  textures_.erase(it);
  tex_cache_image_ = nullptr;
}

bool VulkanRenderer::EvictLeastRecent(uint64_t keep_key) {
  auto victim = textures_.end();
  for (auto it = textures_.begin(); it != textures_.end(); ++it) {
    if (it->first == keep_key || !it->second.image.image || it->second.used_frame >= frame_) {
      continue;
    }
    if (victim == textures_.end() || it->second.used_frame < victim->second.used_frame) {
      victim = it;
    }
  }
  if (victim == textures_.end()) return false;
  EvictTexture(victim, "least recently drawn");
  return true;
}

void VulkanRenderer::EvictTextures(uint64_t keep_key, uint32_t address, uint32_t data_bytes,
                                   uint64_t incoming) {
  // The game reused this memory for another texture: older ones there are gone.
  const uint64_t lo = address, hi = uint64_t(address) + data_bytes;
  for (auto it = textures_.begin(); it != textures_.end();) {
    auto cur = it++;
    const TextureEntry& v = cur->second;
    if (cur->first == keep_key || !v.image.image || v.used_frame >= frame_ || !v.data_bytes) {
      continue;
    }
    if (v.address < hi && lo < uint64_t(v.address) + v.data_bytes) {
      EvictTexture(cur, "its memory now holds another texture");
    }
  }
  while (texture_bytes_ + incoming > texture_budget_ && EvictLeastRecent(keep_key)) {
  }
}

Image* VulkanRenderer::GetTexture(const TextureDesc& t) {
  // A front buffer (or anything else resolved): the resolved image.
  if (auto it = resolved_.find(t.address); it != resolved_.end()) {
    sampled_resolves_.insert(t.address);
    return &it->second;
  }
  if (t.address == front_address_ && front_rt_) {
    if (sampled_resolves_.insert(t.address).second) {
      Log("front buffer %08X is sampled as a texture: copying the frame from now on", t.address);
    }
    return &white_;
  }
  if (t.format != kFmt8888 && t.format != kFmt8) {
    LogOnce("fmt-" + std::to_string(t.format), "unsupported texture format %u (%ux%u)", t.format,
            t.width, t.height);
    return &white_;
  }
  if (!t.host) return &white_;
  const uint64_t key = (uint64_t(t.address) << 32) ^ (uint64_t(t.swizzle) << 26) ^
                       (uint64_t(t.width) << 13) ^ t.height;
  // Same texture as the last draw, already checked this frame.
  if (tex_cache_image_ && key == tex_cache_key_ && t.address == tex_cache_address_) {
    return tex_cache_image_;
  }
  TextureEntry& e = textures_[key];
  e.used_frame = frame_;
  const size_t data_bytes =
      size_t(t.height) * std::max(t.pitch_texels, t.width) * TexelBytes(t.format);
  bool upload = !e.image.image;
  uint64_t hash = 0;
  if (upload || e.checked_frame != frame_) {
    // Once a frame: has the game put other data at this address?
    hash = SampleHash(t.host, data_bytes);
    e.checked_frame = frame_;
    upload = upload || hash != e.content_hash;
  }
  if (upload) {
    const auto t0 = std::chrono::steady_clock::now();
    const bool had_image = e.image.image != VK_NULL_HANDLE;
    if (!had_image) {
      EvictTextures(key, t.address, uint32_t(data_bytes), uint64_t(t.width) * t.height * 4);
    }
    e.address = t.address;
    e.data_bytes = uint32_t(data_bytes);
    e_key_ = key;
    const bool uploaded = UploadTexture(t, e);
    const double ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    stat_upload_ms_ += ms;
    ++stat_uploads_;
    stat_upload_bytes_ += data_bytes;
    if (!uploaded) return &white_;
    e.content_hash = hash;
    LogOnce("tex-" + std::to_string(key) + (had_image ? "-again" : ""),
            "texture %08X %ux%u pitch=%u endian=%u swizzle=%03X uploaded%s (%.1f ms; %.0f MB of "
            "textures)",
            t.address, t.width, t.height, t.pitch_texels, t.endian, t.swizzle,
            had_image ? " again: new data at its address" : "", ms,
            double(texture_bytes_) / (1024.0 * 1024.0));
  }
  tex_cache_key_ = key;
  tex_cache_address_ = t.address;
  tex_cache_image_ = &e.image;
  return &e.image;
}

VkDescriptorSet VulkanRenderer::TextureSet(const Image* im) {
  Slot& sl = slots_[cur_];
  if (auto it = sl.sets.find(im->view); it != sl.sets.end()) return it->second;
  VkDescriptorSetAllocateInfo dai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
  dai.descriptorPool = desc_pool_;
  dai.descriptorSetCount = 1;
  dai.pSetLayouts = &set_layout_;
  VkDescriptorSet set = VK_NULL_HANDLE;
  if (vkAllocateDescriptorSets(device_, &dai, &set) != VK_SUCCESS) return VK_NULL_HANDLE;
  VkDescriptorImageInfo ii{sampler_, im->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
  VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, 0, 0, 1,
                         VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &ii, nullptr, nullptr};
  vkUpdateDescriptorSets(device_, 1, &w, 0, nullptr);
  sl.sets[im->view] = set;
  return set;
}

// ---------------------------------------------------------------------------
// Game-facing calls

void VulkanRenderer::SetRenderTarget(uint32_t surface, uint32_t width, uint32_t height) {
  if (drawlist_frame_ && frame_ == drawlist_frame_) {
    Log("draw frame %llu: render target %08X %ux%u", static_cast<unsigned long long>(frame_),
        surface, width, height);
  }
  if (holding_ && !held_.empty()) ReplayHeld();
  FlushUnderlay();
  if (!surface || !width || !height) {
    EndRendering();
    rt_ = nullptr;
    return;
  }
  Image& im = targets_[surface];
  if (rt_ == &im && im.width == width && im.height == height) return;
  EndRendering();
  if (im.image && (im.width != width || im.height != height)) {
    SubmitAndWaitIdle();
    if (front_rt_ == &im) front_rt_ = nullptr;
    DestroyImage(&im);
  }
  if (!im.image) {
    if (!CreateImage(width, height, VK_FORMAT_R8G8B8A8_UNORM,
                     VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                         VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                     &im)) {
      LogOnce("rtimg", "render target creation failed");
      rt_ = nullptr;
      return;
    }
    im.surface = surface;
    LogOnce("rt-" + std::to_string(surface) + "-" + std::to_string(width), "render target %08X %ux%u",
            surface, width, height);
  }
  rt_ = &im;
  vp_x_ = vp_y_ = 0;
  vp_w_ = width;
  vp_h_ = height;
}

void VulkanRenderer::SetViewport(uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
  vp_x_ = x;
  vp_y_ = y;
  vp_w_ = w;
  vp_h_ = h;
}

void VulkanRenderer::Clear(uint32_t flags, uint32_t argb) {
  if (drawlist_frame_ && frame_ == drawlist_frame_) {
    Log("draw frame %llu: clear flags=%X argb=%08X viewport %ux%u at %u,%u",
        static_cast<unsigned long long>(frame_), flags, argb, vp_w_, vp_h_, vp_x_, vp_y_);
  }
  if (holding_) {
    if (held_gauss_ == 0) return HoldOp(0, nullptr, flags, argb, 0, false);
    DecideHeld();
  }
  ClearNow(flags, argb);
}

void VulkanRenderer::Draw(const DrawDesc& d) {
  if (holding_) {
    if (d.ps == PixelShader::kGauss13) {
      ++held_gauss_;
      return HoldOp(1, &d, 0, 0, 0, false);
    }
    if (held_gauss_ > 0) {
      DecideHeld();
    } else if (held_.size() < 64) {
      return HoldOp(1, &d, 0, 0, 0, false);
    } else {
      ReplayHeld();  // no backdrop blur at the start of this frame
    }
  }
  DrawNow(d);
}

void VulkanRenderer::Resolve(uint32_t dest_address, uint32_t dest_w, uint32_t dest_h,
                             bool is_frame) {
  if (drawlist_frame_ && frame_ == drawlist_frame_) {
    Log("draw frame %llu: resolve to %08X %ux%u%s", static_cast<unsigned long long>(frame_),
        dest_address, dest_w, dest_h, is_frame ? " (frame)" : "");
  }
  if (holding_) {
    // Resolves between the blurs belong to the backdrop; the frame's own
    // resolve ends the hold.
    if (!is_frame) return HoldOp(2, nullptr, dest_address, dest_w, dest_h, false);
    if (held_gauss_ > 0) {
      DecideHeld();
    } else {
      ReplayHeld();
    }
  }
  ResolveNow(dest_address, dest_w, dest_h, is_frame);
}

void VulkanRenderer::HoldOp(int type, const DrawDesc* d, uint32_t a, uint32_t b, uint32_t c,
                            bool frame) {
  HeldOp& op = held_.emplace_back();
  op.type = type;
  if (d) {
    op.d = *d;
    op.verts.assign(d->vertices, d->vertices + size_t(d->vertex_count) * d->stride / 4);
    op.d.vertices = nullptr;
  }
  op.vp[0] = vp_x_;
  op.vp[1] = vp_y_;
  op.vp[2] = vp_w_;
  op.vp[3] = vp_h_;
  op.a = a;
  op.b = b;
  op.c = c;
  op.frame = frame;
}

void VulkanRenderer::ReplayHeld() {
  holding_ = false;
  const uint32_t vx = vp_x_, vy = vp_y_, vw = vp_w_, vh = vp_h_;
  for (HeldOp& op : held_) {
    vp_x_ = op.vp[0];
    vp_y_ = op.vp[1];
    vp_w_ = op.vp[2];
    vp_h_ = op.vp[3];
    if (op.type == 0) {
      ClearNow(op.a, op.b);
    } else if (op.type == 1) {
      op.d.vertices = op.verts.data();
      DrawNow(op.d);
    } else {
      ResolveNow(op.a, op.b, op.c, op.frame);
    }
  }
  vp_x_ = vx;
  vp_y_ = vy;
  vp_w_ = vw;
  vp_h_ = vh;
  held_.clear();
  held_gauss_ = 0;
}

uint64_t VulkanRenderer::HashHeld(bool vertices) const {
  uint64_t h = 1469598103934665603ull;
  auto mix = [&h](const void* p, size_t n) {
    const uint8_t* b = static_cast<const uint8_t*>(p);
    for (size_t i = 0; i < n; ++i) h = (h ^ b[i]) * 1099511628211ull;
  };
  if (rt_) {
    mix(&rt_->surface, sizeof(rt_->surface));
    mix(&rt_->width, sizeof(rt_->width));
    mix(&rt_->height, sizeof(rt_->height));
  }
  for (const HeldOp& op : held_) {
    mix(&op.type, sizeof(op.type));
    mix(op.vp, sizeof(op.vp));
    mix(&op.a, sizeof(op.a));
    mix(&op.b, sizeof(op.b));
    mix(&op.c, sizeof(op.c));
    if (op.type != 1) continue;
    const DrawDesc& d = op.d;
    const uint32_t k[4] = {uint32_t(d.ps), d.topology, d.vertex_count, d.blend};
    mix(k, sizeof(k));
    mix(d.xform, sizeof(d.xform));
    mix(d.psc, sizeof(d.psc));
    if (vertices) mix(op.verts.data(), op.verts.size() * 4);
    if (d.has_tex) {
      const TextureDesc& t = d.tex;
      const uint32_t tk[6] = {t.address, t.width, t.height, t.pitch_texels, t.format, t.swizzle};
      mix(tk, sizeof(tk));
      // Its contents too, unless it is one of this frame's own resolves.
      if (t.host && !resolved_.count(t.address)) {
        const uint64_t th = SampleHash(t.host, size_t(t.pitch_texels) * t.height * 4);
        mix(&th, sizeof(th));
      }
    }
  }
  return h;
}

// The held backdrop at half resolution: drawn into half_rt_ (positions are
// mapped through the full size, scissors and resolves halved, uv offsets
// unchanged), then scaled up into the frame's target.
void VulkanRenderer::ReplayHeldHalf() {
  Image* full = rt_;
  const uint32_t hw = (full->width + 1) / 2, hh = (full->height + 1) / 2;
  BeginCmd();
  EndRendering();
  if (half_rt_.image && (half_rt_.width != hw || half_rt_.height != hh)) {
    SubmitAndWaitIdle();
    BeginCmd();
    DestroyImage(&half_rt_);
  }
  if (!half_rt_.image &&
      !CreateImage(hw, hh, VK_FORMAT_R8G8B8A8_UNORM,
                   VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                       VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                   &half_rt_)) {
    LogOnce("halfrt", "half-resolution backdrop target creation failed: full resolution instead");
    half_backdrop_ = false;
    ReplayHeld();
    return;
  }
  half_rt_.surface = full->surface;
  rt_ = &half_rt_;
  scale_ = 0.5f;
  ReplayHeld();
  BeginCmd();
  EndRendering();
  rt_ = full;
  scale_ = 1.0f;
  underlay_ = &half_rt_;
}

void VulkanRenderer::DecideHeld() {
  const uint64_t h = HashHeld(true);
  if (half_backdrop_ && rt_) {
    // half_rt_ keeps the last backdrop. Reused when the same ops would draw it
    // again, or when only vertices moved (the sky scrolls slowly behind the
    // board) and it was drawn less than backdrop_refresh_ frames ago (0: it
    // stays until something else changes, such as the level).
    const uint64_t hs = HashHeld(false);
    const bool fresh_enough =
        hs == bg_struct_ && (backdrop_refresh_ == 0 || frame_ - bg_frame_ < backdrop_refresh_);
    if (bg_valid_ && (h == bg_hash_ || fresh_enough) && bg_surface_ == rt_->surface &&
        half_rt_.image && half_rt_.width == (rt_->width + 1) / 2 &&
        half_rt_.height == (rt_->height + 1) / 2) {
      holding_ = false;
      held_.clear();
      held_gauss_ = 0;
      underlay_ = &half_rt_;
      ++stat_bg_skips_;
      return;
    }
    ReplayHeldHalf();
    bg_hash_ = h;
    bg_struct_ = hs;
    bg_frame_ = frame_;
    bg_valid_ = underlay_ != nullptr;
    bg_surface_ = rt_->surface;
    return;
  }
  if (rt_ && bg_valid_ && h == bg_hash_ && bg_surface_ == rt_->surface && bg_cache_.image &&
      bg_cache_.width == rt_->width && bg_cache_.height == rt_->height) {
    holding_ = false;
    held_.clear();
    held_gauss_ = 0;
    BeginCmd();
    EndRendering();
    Transition(bg_cache_, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    Transition(*rt_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageCopy r{};
    r.srcSubresource = r.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    r.extent = {rt_->width, rt_->height, 1};
    vkCmdCopyImage(cmd_, bg_cache_.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rt_->image,
                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r);
    ++stat_bg_skips_;
    return;
  }
  if (half_backdrop_ && rt_) {
    ReplayHeldHalf();
  } else {
    ReplayHeld();
  }
  if (!rt_) return;
  if (bg_cache_.image && (bg_cache_.width != rt_->width || bg_cache_.height != rt_->height)) {
    SubmitAndWaitIdle();
    DestroyImage(&bg_cache_);
  }
  if (!bg_cache_.image &&
      !CreateImage(rt_->width, rt_->height, VK_FORMAT_R8G8B8A8_UNORM,
                   VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, &bg_cache_)) {
    LogOnce("bgcache", "backdrop cache image creation failed: the backdrop is drawn every frame");
    skip_unchanged_ = false;
    return;
  }
  BeginCmd();
  EndRendering();
  Transition(*rt_, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
  Transition(bg_cache_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
  VkImageCopy r{};
  r.srcSubresource = r.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  r.extent = {rt_->width, rt_->height, 1};
  vkCmdCopyImage(cmd_, rt_->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, bg_cache_.image,
                 VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r);
  bg_hash_ = h;
  bg_valid_ = true;
  bg_surface_ = rt_->surface;
}

void VulkanRenderer::ClearNow(uint32_t flags, uint32_t argb) {
  if (!rt_ || !(flags & 1)) return;  // D3DCLEAR_TARGET
  const VkRect2D area = TargetRect(vp_x_, vp_y_, vp_w_, vp_h_);
  if (!area.extent.width || !area.extent.height) return;
  VkClearColorValue c{};
  c.float32[0] = float((argb >> 16) & 255) / 255.0f;
  c.float32[1] = float((argb >> 8) & 255) / 255.0f;
  c.float32[2] = float(argb & 255) / 255.0f;
  c.float32[3] = float(argb >> 24) / 255.0f;
  if (!rendering_ && clear_load_) {
    BeginRendering(&area, &c);
    return;
  }
  if (rendering_ && !Contains(pass_area_, area)) EndRendering();
  BeginRendering();
  VkClearAttachment ca{};
  ca.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  ca.colorAttachment = 0;
  ca.clearValue.color = c;
  VkClearRect r{};
  r.rect = area;
  r.layerCount = 1;
  vkCmdClearAttachments(cmd_, 1, &ca, 1, &r);
}

void VulkanRenderer::DrawNow(const DrawDesc& d) {
  if (!rt_ || !d.vertex_count || !d.vertices) return;
  if (d.topology != 4 && d.topology != 5 && d.topology != 6) {
    LogOnce("topo-" + std::to_string(d.topology), "unsupported primitive type %u", d.topology);
    return;
  }
  if (d.stride != 32) return;
  if (debug_ == 1) return;
  BeginCmd();

  // The texture first: uploads can't happen inside a rendering pass.
  Image* tex = &white_;
  if (d.ps != PixelShader::kColor && d.has_tex && debug_ != 2) tex = GetTexture(d.tex);

  const VkDeviceSize vbytes = VkDeviceSize(d.vertex_count) * d.stride;
  if (vbytes > vertices_.size) return;
  VkDeviceSize vertex_offset;
  if (!RingAlloc(vertices_, &vertex_head_, true, vbytes, 32, &vertex_offset)) {
    Flush();
    if (!RingAlloc(vertices_, &vertex_head_, true, vbytes, 32, &vertex_offset)) return;
  }
  VkDescriptorSet set = TextureSet(tex);
  if (!set) {
    // Pool spent: carry on in the other slot (a fresh pool and ring).
    Flush();
    set = TextureSet(tex);
    if (!set || !RingAlloc(vertices_, &vertex_head_, true, vbytes, 32, &vertex_offset)) return;
  }
  VkPipeline pipe = GetPipeline(debug_ == 2 ? PixelShader::kColor : d.ps, d.topology,
                                debug_ == 3 ? 0x00010001u : d.blend);
  if (!pipe) return;
  ++stat_draws_;
  if (stats_frames_ > 0 || drawlist_frame_) {
    const double px = EstimatePixels(d, float(rt_->width), float(rt_->height));
    stat_pixels_ += px;
    const bool opaque = (d.blend & 0x1FFF1FFFu) == 0x00010001u;
    if (!opaque) stat_blended_pixels_ += px;
    if (drawlist_frame_ && frame_ == drawlist_frame_) {
      Log("draw frame %llu: ps=%d topo=%u verts=%u blend=%08X ~%.0f px; tex %ux%u @%08X",
          static_cast<unsigned long long>(frame_), int(d.ps), d.topology, d.vertex_count, d.blend,
          px, d.has_tex ? d.tex.width : 0, d.has_tex ? d.tex.height : 0,
          d.has_tex ? d.tex.address : 0);
    }
  }
  std::memcpy(vertices_.map + vertex_offset, d.vertices, vbytes);

  const VkRect2D sc = TargetRect(vp_x_, vp_y_, vp_w_, vp_h_);
  // Drawing outside a pass's render area is undefined: start a full pass.
  if (rendering_ && !Contains(pass_area_, sc)) EndRendering();
  BeginRendering();
  if (!viewport_valid_) {
    // Positions are target pixels: the viewport covers the whole target and
    // the game's viewport becomes the scissor.
    VkViewport vp{0.0f, 0.0f, float(rt_->width), float(rt_->height), 0.0f, 1.0f};
    vkCmdSetViewport(cmd_, 0, 1, &vp);
    viewport_valid_ = true;
  }
  if (!scissor_valid_ || std::memcmp(&sc, &last_scissor_, sizeof(sc)) != 0) {
    vkCmdSetScissor(cmd_, 0, 1, &sc);
    last_scissor_ = sc;
    scissor_valid_ = true;
  }
  if (pipe != bound_pipe_) {
    vkCmdBindPipeline(cmd_, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    bound_pipe_ = pipe;
    ++stat_pipe_binds_;
  }
  if (set != bound_set_) {
    vkCmdBindDescriptorSets(cmd_, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &set, 0,
                            nullptr);
    bound_set_ = set;
    ++stat_set_binds_;
  }
  PushBlock pb{};
  std::memcpy(pb.xform, d.xform, sizeof(pb.xform));
  if (half_pixel_) {
    pb.misc[0] = 1.0f / float(rt_->width);
    pb.misc[1] = 1.0f / float(rt_->height);
  }
  pb.misc[2] = float(rt_->width) / scale_;
  pb.misc[3] = float(rt_->height) / scale_;
  std::memcpy(pb.psc, d.psc, sizeof(pb.psc));
  if (!push_valid_ || std::memcmp(&pb, &last_push_, sizeof(pb)) != 0) {
    vkCmdPushConstants(cmd_, layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                       kPushSize, &pb);
    last_push_ = pb;
    push_valid_ = true;
  }
  // The ring is bound once per command buffer; each draw starts at its own
  // vertex (allocations are 32-byte aligned, one vertex).
  if (!vertices_bound_) {
    const VkBuffer vb = vertices_.buffer;
    const VkDeviceSize zero = 0;
    vkCmdBindVertexBuffers(cmd_, 0, 1, &vb, &zero);
    vertices_bound_ = true;
  }
  vkCmdDraw(cmd_, d.vertex_count, 1, uint32_t(vertex_offset / 32), 0);
}

void VulkanRenderer::ResolveNow(uint32_t dest_address, uint32_t dest_w, uint32_t dest_h,
                                bool is_frame) {
  tex_cache_image_ = nullptr;  // a resolved image may now stand at an address
  FlushUnderlay();
  if (!rt_ || !dest_address || !dest_w || !dest_h) return;
  if (is_frame && direct_present_ && !sampled_resolves_.count(dest_address)) {
    // Nothing samples the frame: the present pass reads the target itself.
    // (A stale copy from before it was sampled must not be found.)
    front_address_ = dest_address;
    front_rt_ = rt_;
    front_w_ = std::min(dest_w, rt_->width);
    front_h_ = std::min(dest_h, rt_->height);
    ++stat_direct_;
    return;
  }
  ++stat_copies_;
  if (scale_ != 1.0f) {
    dest_w = std::max(1u, uint32_t(dest_w * scale_));
    dest_h = std::max(1u, uint32_t(dest_h * scale_));
  }
  BeginCmd();
  EndRendering();
  Image& dst = resolved_[dest_address];
  if (dst.image && (dst.width != dest_w || dst.height != dest_h)) {
    SubmitAndWaitIdle();
    BeginCmd();
    for (Slot& sl : slots_) sl.sets.erase(dst.view);
    DestroyImage(&dst);
  }
  if (!dst.image &&
      !CreateImage(dest_w, dest_h, VK_FORMAT_R8G8B8A8_UNORM,
                   VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                       VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                   &dst)) {
    LogOnce("resolveimg", "resolve image creation failed");
    return;
  }
  Transition(*rt_, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
  Transition(dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
  VkImageCopy r{};
  r.srcSubresource = r.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  r.extent = {std::min(dest_w, rt_->width), std::min(dest_h, rt_->height), 1};
  vkCmdCopyImage(cmd_, rt_->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst.image,
                 VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r);
  Transition(dst, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  if (is_frame) {
    front_address_ = dest_address;
    front_rt_ = nullptr;
  }
}

VkPipeline VulkanRenderer::GetPresentPipeline(VkFormat format) {
  auto it = present_pipelines_.find(uint32_t(format));
  if (it != present_pipelines_.end()) return it->second;
  VkPipelineShaderStageCreateInfo stages[2]{};
  stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
               VK_SHADER_STAGE_VERTEX_BIT, mod_present_vert_, "main", nullptr};
  stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
               VK_SHADER_STAGE_FRAGMENT_BIT, mod_present_frag_, "main", nullptr};
  VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
  VkPipelineInputAssemblyStateCreateInfo ia{
      VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
  ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
  VkPipelineViewportStateCreateInfo vps{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
  vps.viewportCount = 1;
  vps.scissorCount = 1;
  VkPipelineRasterizationStateCreateInfo rs{
      VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
  rs.polygonMode = VK_POLYGON_MODE_FILL;
  rs.cullMode = VK_CULL_MODE_NONE;
  rs.lineWidth = 1.0f;
  VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
  ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
  VkPipelineColorBlendAttachmentState ba{};
  ba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                      VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
  VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
  cb.attachmentCount = 1;
  cb.pAttachments = &ba;
  VkDynamicState dyn_states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
  VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
  ds.dynamicStateCount = 2;
  ds.pDynamicStates = dyn_states;
  VkPipelineRenderingCreateInfoKHR rci{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO_KHR};
  rci.colorAttachmentCount = 1;
  rci.pColorAttachmentFormats = &format;
  VkGraphicsPipelineCreateInfo gpci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
  gpci.pNext = &rci;
  gpci.stageCount = 2;
  gpci.pStages = stages;
  gpci.pVertexInputState = &vi;
  gpci.pInputAssemblyState = &ia;
  gpci.pViewportState = &vps;
  gpci.pRasterizationState = &rs;
  gpci.pMultisampleState = &ms;
  gpci.pColorBlendState = &cb;
  gpci.pDynamicState = &ds;
  gpci.layout = layout_;
  VkPipeline p = VK_NULL_HANDLE;
  if (vkCreateGraphicsPipelines(device_, VK_NULL_HANDLE, 1, &gpci, nullptr, &p) != VK_SUCCESS) {
    LogOnce("present-pipeline", "present pipeline creation failed (format %d)", int(format));
  }
  present_pipelines_[uint32_t(format)] = p;
  return p;
}

void VulkanRenderer::RecordPresent(const PresentTarget& t) {
  Image* srcp = front_rt_;
  // uv scale (the frame's part of the source), filter (see present.frag).
  float push[4] = {1.0f, 1.0f, float(present_filter_), 0.0f};
  if (srcp) {
    if (!srcp->image) return;
    push[0] = float(front_w_) / float(srcp->width);
    push[1] = float(front_h_) / float(srcp->height);
  } else {
    auto it = resolved_.find(front_address_);
    if (it == resolved_.end()) return;
    srcp = &it->second;
  }
  Image& src = *srcp;
  VkPipeline pipe = GetPresentPipeline(t.format);
  if (!pipe) return;
  BeginCmd();
  EndRendering();
  Transition(src, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  VkDescriptorSet set = TextureSet(&src);
  if (!set) {
    Flush();
    set = TextureSet(&src);
    if (!set) return;
  }
  // The target isn't ours: borrow it as an Image for the layout transitions.
  Image dst;
  dst.image = t.image;
  dst.layout = t.written_before ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
                                : VK_IMAGE_LAYOUT_UNDEFINED;
  Transition(dst, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
  VkRenderingAttachmentInfoKHR ca{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO_KHR};
  ca.imageView = t.view;
  ca.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  ca.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
  ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
  VkRenderingInfoKHR ri{VK_STRUCTURE_TYPE_RENDERING_INFO_KHR};
  ri.renderArea = {{0, 0}, {t.width, t.height}};
  ri.layerCount = 1;
  ri.colorAttachmentCount = 1;
  ri.pColorAttachments = &ca;
  cmd_begin_rendering_(cmd_, &ri);
  vkCmdBindPipeline(cmd_, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
  vkCmdBindDescriptorSets(cmd_, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &set, 0, nullptr);
  vkCmdPushConstants(cmd_, layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                     sizeof(push), push);
  VkViewport vp{0.0f, 0.0f, float(t.width), float(t.height), 0.0f, 1.0f};
  vkCmdSetViewport(cmd_, 0, 1, &vp);
  VkRect2D sc{{0, 0}, {t.width, t.height}};
  vkCmdSetScissor(cmd_, 0, 1, &sc);
  vkCmdDraw(cmd_, 3, 1, 0, 0);
  cmd_end_rendering_(cmd_);
  Transition(dst, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  scissor_valid_ = false;
  bound_pipe_ = VK_NULL_HANDLE;
  bound_set_ = VK_NULL_HANDLE;
  push_valid_ = false;
}

void VulkanRenderer::EndFrame(const PresentTarget* target) {
  tex_cache_image_ = nullptr;  // the next frame checks each texture again
  if (holding_) ReplayHeld();
  FlushUnderlay();
  holding_ = skip_unchanged_;
  ++frame_;
  if (frame_ % 120 == 0) {
    // Textures unused for 1800 frames are freed while textures fill more
    // than 3/4 of the budget, least recently drawn first.
    constexpr uint64_t kIdleFrames = 1800;
    while (texture_bytes_ > texture_budget_ / 4 * 3) {
      auto victim = textures_.end();
      for (auto it = textures_.begin(); it != textures_.end(); ++it) {
        if (it->second.image.image && it->second.used_frame + kIdleFrames < frame_ &&
            (victim == textures_.end() || it->second.used_frame < victim->second.used_frame)) {
          victim = it;
        }
      }
      if (victim == textures_.end()) break;
      EvictTexture(victim, "unused for 1800 frames");
    }
  }
  const bool dump = dump_every_ > 0 && dumps_written_ < kMaxDumps && front_address_ &&
                    (frame_ % uint64_t(dump_every_)) == 0;
  if (target) RecordPresent(*target);
  if (cmd_open_) Submit(dump);
  if (stats_frames_ > 0 && frame_ % uint64_t(stats_frames_) == 0) {
    const auto now = std::chrono::steady_clock::now();
    const double secs = std::chrono::duration<double>(now - stat_t0_).count();
    const double n = double(stats_frames_);
    Log("frames %llu: %.1f fps; per frame %.1f draws (%.1f pipeline, %.1f texture binds), "
        "%.1f passes, %.2f submits, GPU %.2f ms, waiting for it %.2f ms; %.2f uploads, %.0f KB, "
        "%.2f ms CPU; frame copies %.2f, direct presents %.2f, backdrop reused %.2f; textures %.0f MB; "
        "~%.2f Mpix drawn (%.2f blended)",
        static_cast<unsigned long long>(frame_), secs > 0 ? n / secs : 0.0, stat_draws_ / n,
        stat_pipe_binds_ / n, stat_set_binds_ / n, stat_passes_ / n, stat_submits_ / n,
        stat_gpu_samples_ ? stat_gpu_ms_ / double(stat_gpu_samples_) * (stat_submits_ / n) : 0.0,
        stat_wait_ms_ / n, stat_uploads_ / n, stat_upload_bytes_ / n / 1024.0,
        stat_upload_ms_ / n, stat_copies_ / n, stat_direct_ / n, stat_bg_skips_ / n,
        double(texture_bytes_) / (1024.0 * 1024.0), stat_pixels_ / n / 1e6,
        stat_blended_pixels_ / n / 1e6);
    stat_pixels_ = stat_blended_pixels_ = 0.0;
    stat_draws_ = stat_passes_ = stat_submits_ = stat_pipe_binds_ = stat_set_binds_ = 0;
    stat_gpu_samples_ = stat_uploads_ = stat_upload_bytes_ = stat_copies_ = stat_direct_ = 0;
    stat_bg_skips_ = 0;
    stat_wait_ms_ = stat_gpu_ms_ = stat_upload_ms_ = 0.0;
    stat_t0_ = now;
  }
}

}  // namespace

bool PresentMode() {
  static const bool on = EnvInt("REPIGGLE_NATIVE_PRESENT", 0) != 0;
  return on;
}

bool NativePresents() {
  static const bool on = PresentMode() && EnvInt("REPIGGLE_NATIVE_OFF", 0) == 0;
  return on;
}

Renderer* Renderer::Get() {
  static Renderer* instance = []() -> Renderer* {
    // REPIGGLE_NATIVE_OFF=1: no native renderer at all (the hooks pass
    // straight through), for comparing against the SDK GPU path alone.
    if (EnvInt("REPIGGLE_NATIVE_OFF", 0) != 0) {
      Log("native renderer off (REPIGGLE_NATIVE_OFF=1): SDK GPU path only");
      return nullptr;
    }
    ExternalDevice ext;
    const bool external = PresentMode();
    if (external && !GetSdkDevice(&ext)) {
      Log("native renderer disabled: present mode needs the SDK's Vulkan presenter");
      return nullptr;
    }
    auto* r = new VulkanRenderer();
    if (!r->Init(external ? &ext : nullptr)) {
      Log("native renderer disabled: Vulkan setup failed");
      return nullptr;
    }
    return r;
  }();
  return instance;
}

}  // namespace repiggle::native
