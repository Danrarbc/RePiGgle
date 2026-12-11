// Xbox Live stats and leaderboard calls.
//
// RePiGgle can never reach Xbox Live, so these report "no results" instead
// of the SDK's behaviour (success with nothing filled in), which the game
// trusts. The overrides live in this executable, not in the SDK that
// RePiGgle2 shares: a definition here takes precedence over the SDK
// library's export of the same name.

#include <dlfcn.h>

#include <cstdint>
#include <cstring>

#include <rex/hook.h>
#include <rex/logging.h>

namespace {

using ImportFn = void (*)(PPCContext&, uint8_t*);

// XGI message for XUserReadStats. Its buffer is 28 bytes:
// title id, xuid count, xuids, spec count, specs, results size, results.
constexpr uint32_t kMsgUserReadStats = 0x000B0021;

// Win32 ERROR_FUNCTION_FAILED.
constexpr uint32_t kErrorFunctionFailed = 0x65B;

uint32_t LoadBE32(const uint8_t* base, uint32_t guest_addr) {
  uint32_t v;
  std::memcpy(&v, base + guest_addr, 4);
  return __builtin_bswap32(v);
}

void StoreBE32(uint8_t* base, uint32_t guest_addr, uint32_t value) {
  value = __builtin_bswap32(value);
  std::memcpy(base + guest_addr, &value, 4);
}

ImportFn SdkStartIORequest() {
  static ImportFn fn =
      reinterpret_cast<ImportFn>(dlsym(RTLD_NEXT, "__imp__XMsgStartIORequest"));
  return fn;
}

}  // namespace

// XMsgStartIORequest(app, message, overlapped, buffer, buffer_length).
// After a level the game reads its leaderboard with XUserReadStats and
// follows the first row of the first view. The SDK returns success without
// writing the results, so the game read leftover memory and crashed. Give it
// an empty XUSER_STATS_READ_RESULTS (zero views, no view array), which the
// game already handles, then let the SDK complete the request as usual.
extern "C" REX_FUNC(__imp__XMsgStartIORequest) {
  const uint32_t message = ctx.r4.u32;
  const uint32_t buffer = ctx.r6.u32;
  const uint32_t buffer_length = ctx.r7.u32;
  if (message == kMsgUserReadStats && buffer && buffer_length >= 28) {
    const uint32_t results_size = LoadBE32(base, buffer + 20);
    const uint32_t results = LoadBE32(base, buffer + 24);
    if (results && results_size >= 8) {
      StoreBE32(base, results + 0, 0);  // dwNumViews
      StoreBE32(base, results + 4, 0);  // pViews
    }
  }
  ImportFn sdk = SdkStartIORequest();
  if (!sdk) {
    REXKRNL_ERROR("RePiGgle: SDK XMsgStartIORequest not found");
    ctx.r3.u64 = kErrorFunctionFailed;
    return;
  }
  sdk(ctx, base);
}

// The SDK's stub leaves r3 untouched, so the game saw its own first
// argument as the result. No leaderboards offline: fail the call.
REX_STUB_RETURN(__imp__XamUserCreateStatsEnumerator, kErrorFunctionFailed)
