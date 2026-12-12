// TU3's job pool: stop its idle workers spinning.
//
// The title update adds a job pool (set up by sub_8270D280) with five worker
// threads running sub_8270D0F8. They all wait on one manual-reset event:
//
//   for (;;) {
//     WaitForSingleObject(pool->event, INFINITE);   // sub_82464DA8
//     if (pool->next >= pool->count) continue;      // +40, +36: nothing to do
//     ... take jobs; the event is cleared only by a worker that enters the
//     queue's critical section and finds it empty ...
//   }
//
// Once the last job is taken, the event is left signalled and every worker goes
// round the first loop for good: the wait returns at once and finds no work.
// On the 360 that burns five hardware threads the game has to spare. Here it is
// five host threads at 100% CPU, which on the Pi's four cores starves the game
// and render threads (levels at 10-15 fps).
//
// The fix: when a worker's wait returns with no work queued, sleep briefly
// before it waits again. The event is never touched, so a job posted at any
// moment is still seen, at most kIdleSleep later.

#include "generated/default/peggle_init.h"
#include "variant.h"

#if PEGGLE_TU3

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <thread>

namespace {
// Return address of the worker loop's wait (sub_8270D0F8, bl at 0x8270D13C).
constexpr uint32_t kWorkerWaitReturn = 0x8270D140;
constexpr uint32_t kPoolNext = 40;
constexpr uint32_t kPoolCount = 36;
constexpr auto kIdleSleep = std::chrono::microseconds(200);

// REPIGGLE_JOBPOOL_LOG=1: once a second, how many waits the workers made and
// how many of those found no work.
std::atomic<uint64_t> g_waits{0}, g_idle{0}, g_other{0};
void MaybeLog() {
  static const bool on = [] {
    const char* e = std::getenv("REPIGGLE_JOBPOOL_LOG");
    return e && *e == '1';
  }();
  if (!on) return;
  using clock = std::chrono::steady_clock;
  static std::atomic<int64_t> next{0};
  const int64_t now = clock::now().time_since_epoch() / std::chrono::milliseconds(1);
  int64_t due = next.load();
  if (now < due || !next.compare_exchange_strong(due, now + 1000)) return;
  std::fprintf(stderr, "[RP-JOBPOOL] worker waits %llu, idle %llu, other waits %llu\n",
               (unsigned long long)g_waits.exchange(0), (unsigned long long)g_idle.exchange(0),
               (unsigned long long)g_other.exchange(0));
}
}  // namespace

// WaitForSingleObject(handle, INFINITE), not alertable.
extern "C" REX_FUNC(sub_82464DA8) {
  const uint32_t return_to = uint32_t(ctx.lr);
  const uint32_t pool = ctx.r30.u32;  // the worker keeps the pool in r30
  __imp__sub_82464DA8(ctx, base);
  if (return_to != kWorkerWaitReturn) {
    g_other.fetch_add(1, std::memory_order_relaxed);
  } else {
    g_waits.fetch_add(1, std::memory_order_relaxed);
    if (int32_t(REX_LOAD_U32(pool + kPoolNext)) >= int32_t(REX_LOAD_U32(pool + kPoolCount))) {
      g_idle.fetch_add(1, std::memory_order_relaxed);
      std::this_thread::sleep_for(kIdleSleep);
    }
  }
  MaybeLog();
}

#endif  // PEGGLE_TU3
