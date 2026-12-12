// RePiGgle native renderer, present mode (REPIGGLE_NATIVE_PRESENT=1).
// Adapted from RePiGgle2's.
//
// The native renderer's frames become what the window shows, and the SDK GPU
// path stops rendering:
//
// - The renderer runs on the SDK's Vulkan device (the presenter's), and each
//   frame is drawn into the presenter's guest output image through
//   Presenter::RefreshGuestOutput, the entry point the SDK's command
//   processor uses at a swap. The SDK window, overlay and menus keep working.
// - Every frame's swap packet is marked "skip", which the SDK supports for its
//   adaptive frameskip: the command processor still parses the command stream
//   (fences, interrupts and frame pacing behave as before) but skips draws,
//   resolves and its own present. That needs adaptive_frameskip on, so
//   present mode forces it on.
// - VdSwap also calls IGraphicsSystem::set_skip_gpu_draw(false) on most
//   frames, which clears the skip state before the command processor reaches
//   the marked packet. The function isn't exported, so present mode
//   redirects its vtable slot to a version that always passes true.

#include "generated/default/peggle_init.h"

// The SDK's UI library (presenter included) is compiled with this defined and
// it adds members to the presenter classes; without it the presenter's
// layout here wouldn't match the library's (checked below before use).
#ifndef REX_HAS_FIDELITYFX_SDK
#define REX_HAS_FIDELITYFX_SDK 1
#endif

// SDK headers before native_renderer.h: the SDK's Vulkan header setup has to
// come first.
#include <rex/cvar.h>
#include <rex/logging/api.h>
#include <rex/runtime.h>
#include <rex/system/interfaces/graphics.h>
#include <rex/ui/flags.h>
#include <rex/ui/presenter.h>
#include <rex/ui/vulkan/device.h>
#include <rex/ui/vulkan/instance.h>
#include <rex/ui/vulkan/presenter.h>
#include <rex/ui/vulkan/provider.h>

#include "native_renderer.h"

#include <dlfcn.h>
#include <sys/mman.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <cstring>

namespace repiggle::native {
namespace {

void Log(const char* msg) {
  std::printf("[RP-NATIVE] %s\n", msg);
  std::fflush(stdout);
}

rex::system::IGraphicsSystem* VulkanGraphicsSystem() {
  auto* rt = rex::Runtime::instance();
  if (!rt) return nullptr;
  auto* gs = rt->graphics_system();
  if (!gs || gs->name() != "Vulkan") return nullptr;
  return gs;
}

rex::ui::vulkan::VulkanPresenter* SdkPresenter() {
  auto* gs = VulkanGraphicsSystem();
  return gs ? static_cast<rex::ui::vulkan::VulkanPresenter*>(gs->presenter()) : nullptr;
}

// IGraphicsSystem::set_skip_gpu_draw, redirected in present mode.
using SetSkipFn = void (*)(rex::system::IGraphicsSystem*, bool);
SetSkipFn g_original_set_skip = nullptr;

void ForcedSetSkip(rex::system::IGraphicsSystem* self, bool skip) {
  g_original_set_skip(self, (PresentMode() && Renderer::Get()) ? true : skip);
}

// Replaces the set_skip_gpu_draw slot in the graphics system's vtable. The
// current entry must point into the SDK's GPU library before anything is
// written.
bool RedirectSetSkip(rex::system::IGraphicsSystem* gs) {
  auto pmf = &rex::system::IGraphicsSystem::set_skip_gpu_draw;
  struct {
    uintptr_t ptr;
    ptrdiff_t adj;
  } rep;
  static_assert(sizeof(pmf) == sizeof(rep), "unexpected member function pointer size");
  std::memcpy(&rep, &pmf, sizeof(rep));
#if defined(__aarch64__) || defined(__arm__)
  // ARM C++ ABI: the virtual flag is the low bit of adj; ptr is the byte offset.
  if (!(rep.adj & 1) || (rep.adj >> 1) != 0) return false;
  const size_t slot = rep.ptr / sizeof(void*);
#else
  // Itanium C++ ABI (x86-64): ptr = 1 + byte offset into the vtable.
  if (!(rep.ptr & 1) || rep.adj != 0) return false;
  const size_t slot = (rep.ptr - 1) / sizeof(void*);
#endif
  void** vtable = *reinterpret_cast<void***>(gs);
  void* current = vtable[slot];
  if (current == reinterpret_cast<void*>(&ForcedSetSkip)) return true;
  Dl_info info{};
  if (!dladdr(current, &info) || !info.dli_fname || !std::strstr(info.dli_fname, "rexgpu")) {
    return false;
  }
  const uintptr_t page_size = uintptr_t(sysconf(_SC_PAGESIZE));
  const uintptr_t entry = reinterpret_cast<uintptr_t>(&vtable[slot]);
  const uintptr_t first = entry & ~(page_size - 1);
  const size_t length = ((entry + sizeof(void*) + page_size - 1) & ~(page_size - 1)) - first;
  if (mprotect(reinterpret_cast<void*>(first), length, PROT_READ | PROT_WRITE) != 0) return false;
  g_original_set_skip = reinterpret_cast<SetSkipFn>(current);
  vtable[slot] = reinterpret_cast<void*>(&ForcedSetSkip);
  mprotect(reinterpret_cast<void*>(first), length, PROT_READ);
  return true;
}

}  // namespace

bool GetSdkDevice(ExternalDevice* out) {
  auto* presenter = SdkPresenter();
  if (!presenter) {
    Log("present mode: no Vulkan presenter (is the graphics API set to Vulkan?)");
    return false;
  }
  // The device comes from the provider (whose header has no build-dependent
  // members). The presenter must report the same one; if it doesn't, the
  // presenter's layout here doesn't match the SDK library's: refuse.
  auto* provider =
      static_cast<rex::ui::vulkan::VulkanProvider*>(VulkanGraphicsSystem()->provider());
  const rex::ui::vulkan::VulkanDevice* dev = provider ? provider->vulkan_device() : nullptr;
  if (!dev) {
    Log("present mode: no Vulkan device from the SDK's graphics provider");
    return false;
  }
  if (presenter->vulkan_device() != dev) {
    Log("present mode: the SDK presenter's layout doesn't match these headers; refusing");
    return false;
  }
  if (!dev->properties().dynamicRendering) {
    Log("present mode: the SDK's Vulkan device doesn't have dynamic rendering enabled");
    return false;
  }
  // The renderer calls the Vulkan loader's exported functions directly, which
  // is only valid if the SDK loaded the same loader library.
  void* loader = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_NOLOAD);
  void* ours = loader ? dlsym(loader, "vkGetInstanceProcAddr") : nullptr;
  if (loader) dlclose(loader);
  if (!ours ||
      reinterpret_cast<void*>(dev->vulkan_instance()->functions().vkGetInstanceProcAddr) != ours) {
    Log("present mode: the SDK uses a different Vulkan loader than RePiGgle");
    return false;
  }
  out->instance = dev->vulkan_instance()->instance();
  out->physical_device = dev->physical_device();
  out->device = dev->device();
  out->queue_family = dev->queue_family_graphics_compute();
  out->with_queue = [dev](const std::function<void(VkQueue)>& fn) {
    const auto acquisition = dev->AcquireQueue(dev->queue_family_graphics_compute(), 0);
    fn(acquisition.queue());
  };
  out->cmd_begin_rendering = dev->functions().vkCmdBeginRendering;
  out->cmd_end_rendering = dev->functions().vkCmdEndRendering;
  if (!RedirectSetSkip(VulkanGraphicsSystem())) {
    Log("present mode: couldn't redirect set_skip_gpu_draw; refusing");
    return false;
  }
  Log("present mode: the SDK's draws, resolves and presents are skipped from now on");
  return out->cmd_begin_rendering && out->cmd_end_rendering;
}

// Called at the game's Present instead of Renderer::EndFrame.
void PresentFrame(Renderer* r) {
  auto* presenter = SdkPresenter();
  if (!presenter || !r->HasFrame()) {
    r->EndFrame(nullptr);
    return;
  }
  bool ended = false;
  presenter->RefreshGuestOutput(
      1280, 720, 1280, 720, [&](rex::ui::Presenter::GuestOutputRefreshContext& context) {
        auto& vk_context =
            static_cast<rex::ui::vulkan::VulkanPresenter::VulkanGuestOutputRefreshContext&>(
                context);
        context.SetIs8bpc(true);
        PresentTarget t;
        t.image = vk_context.image();
        t.view = vk_context.image_view();
        t.format = rex::ui::vulkan::VulkanPresenter::kGuestOutputFormat;
        t.width = 1280;
        t.height = 720;
        t.written_before = vk_context.image_ever_written_previously();
        r->EndFrame(&t);
        ended = true;
        return true;
      });
  if (!ended) r->EndFrame(nullptr);
}

}  // namespace repiggle::native

// VdSwap (the kernel import) writes the swap packet into the ring buffer; its
// last dword is the "skip this frame's GPU work" flag. In present mode set it
// on every frame, before the command processor can see the packet. Called by
// menu.cpp's VdSwap override after the SDK's VdSwap, with the packet buffer
// (the r3 VdSwap was called with).
void repiggle::native::AfterVdSwap(uint8_t* base, uint32_t buffer) {
  if (!PresentMode() || !Renderer::Get()) return;
  // Packet layout written by VdSwap: [0..6] fetch constant, [7] PM4_XE_SWAP
  // header, [8] 'SWAP', [9] front buffer, [10] width, [11] height, [12] skip.
  constexpr uint32_t kSwapSignature = 0x53574150u;  // 'SWAP'
  if (REX_LOAD_U32(buffer + 8 * 4) != kSwapSignature) {
    static std::atomic<bool> warned{false};
    if (!warned.exchange(true)) {
      std::printf("[RP-NATIVE] VdSwap packet not where expected; the SDK keeps presenting\n");
      std::fflush(stdout);
    }
    return;
  }
  REXCVAR_SET(adaptive_frameskip, true);
  REX_STORE_U32(buffer + 12 * 4, 1u);
  if (auto* rt = rex::Runtime::instance()) {
    if (auto* gs = rt->graphics_system()) gs->set_skip_gpu_draw(true);
  }
}
