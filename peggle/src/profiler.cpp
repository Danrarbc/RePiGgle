// Stack sampler for the game thread, for measuring on machines without perf.
//
// REPIGGLE_PROFILE="start,seconds[,wall]": from <start> seconds after the
// first frame, sample the thread that presents frames (the game thread) for
// <seconds> seconds: every millisecond of its CPU time, or with ",wall" every
// millisecond of real time, so time spent blocked (locks, fences, sleeps)
// shows up too. The kernel may deliver fewer signals than that (it checks CPU
// timers on its tick). Each sample is the interrupted address, the link
// register and up to 14 frame-pointer return addresses, written with the
// process's memory map to repiggle_profile.txt in the working directory. Turn
// them into names with scratch/profile_report.py (llvm-symbolizer).
//
// ProfileTick() is called once per frame from the Present hook.

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#if defined(__linux__)
#include <pthread.h>
#include <signal.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>

#include <atomic>
#include <chrono>

namespace {

constexpr int kDepth = 16;  // pc, lr, then frame-pointer return addresses
constexpr int kMaxSamples = 60000;

struct Sample {
  uintptr_t a[kDepth];
};

Sample* g_samples = nullptr;
std::atomic<int> g_count{0};
uintptr_t g_stack_lo = 0, g_stack_hi = 0;
timer_t g_timer{};
int g_state = 0;  // 0 idle, 1 waiting to start, 2 sampling, 3 done
double g_start = 0, g_secs = 0;
bool g_wall = false;
std::chrono::steady_clock::time_point g_t0, g_sample_t0;

void OnSample(int, siginfo_t*, void* uctx) {
  const int i = g_count.fetch_add(1, std::memory_order_relaxed);
  if (i >= kMaxSamples) return;
  Sample& s = g_samples[i];
  for (uintptr_t& v : s.a) v = 0;
  auto* uc = static_cast<ucontext_t*>(uctx);
#if defined(__aarch64__)
  s.a[0] = uc->uc_mcontext.pc;
  s.a[1] = uc->uc_mcontext.regs[30];
  uintptr_t fp = uc->uc_mcontext.regs[29];
#elif defined(__x86_64__)
  s.a[0] = uc->uc_mcontext.gregs[REG_RIP];
  s.a[1] = 0;
  uintptr_t fp = uc->uc_mcontext.gregs[REG_RBP];
#else
  uintptr_t fp = 0;
#endif
  // Frame records are {previous fp, return address}; only follow ones that
  // stay inside this thread's stack and move up it.
  for (int d = 2; d < kDepth; ++d) {
    if (fp < g_stack_lo || fp + 16 > g_stack_hi || (fp & 7)) break;
    const uintptr_t* rec = reinterpret_cast<const uintptr_t*>(fp);
    s.a[d] = rec[1];
    if (rec[0] <= fp) break;
    fp = rec[0];
  }
}

bool StartSampling() {
  pthread_attr_t attr;
  if (pthread_getattr_np(pthread_self(), &attr) != 0) return false;
  void* lo = nullptr;
  size_t size = 0;
  pthread_attr_getstack(&attr, &lo, &size);
  pthread_attr_destroy(&attr);
  g_stack_lo = reinterpret_cast<uintptr_t>(lo);
  g_stack_hi = g_stack_lo + size;
  g_samples = static_cast<Sample*>(std::calloc(kMaxSamples, sizeof(Sample)));
  if (!g_samples) return false;
  struct sigaction sa {};
  sa.sa_sigaction = OnSample;
  sa.sa_flags = SA_SIGINFO | SA_RESTART;
  sigemptyset(&sa.sa_mask);
  sigaction(SIGPROF, &sa, nullptr);
  clockid_t clock = CLOCK_MONOTONIC;
  if (!g_wall && pthread_getcpuclockid(pthread_self(), &clock) != 0) return false;
  sigevent sev{};
  sev.sigev_notify = SIGEV_THREAD_ID;
  sev.sigev_signo = SIGPROF;
  sev._sigev_un._tid = gettid();
  if (timer_create(clock, &sev, &g_timer) != 0) return false;
  itimerspec its{};
  its.it_interval.tv_nsec = 1000000;  // 1 ms of the thread's CPU time
  its.it_value.tv_nsec = 1000000;
  return timer_settime(g_timer, 0, &its, nullptr) == 0;
}

void StopAndWrite() {
  timer_delete(g_timer);
  const double wall =
      std::chrono::duration<double>(std::chrono::steady_clock::now() - g_sample_t0).count();
  const int n = std::min(g_count.load(), kMaxSamples);
  FILE* f = std::fopen("repiggle_profile.txt", "w");
  if (!f) return;
  std::fprintf(f, "# samples %d wall %.2f s clock %s\n", n, wall, g_wall ? "wall" : "cpu");
  if (FILE* m = std::fopen("/proc/self/maps", "r")) {
    char line[512];
    while (std::fgets(line, sizeof(line), m)) {
      if (std::strstr(line, " r-xp ") || std::strstr(line, " r--p 00000000 ")) {
        std::fprintf(f, "# map %s", line);
      }
    }
    std::fclose(m);
  }
  for (int i = 0; i < n; ++i) {
    for (int d = 0; d < kDepth; ++d) {
      std::fprintf(f, d ? " %lx" : "%lx", static_cast<unsigned long>(g_samples[i].a[d]));
    }
    std::fputc('\n', f);
  }
  std::fclose(f);
  std::fprintf(stderr, "[RP-PROFILE] wrote %d samples over %.1f s to repiggle_profile.txt\n", n,
               wall);
}

}  // namespace

void ProfileTick() {
  if (g_state == 3) return;
  if (g_state == 0) {
    const char* env = std::getenv("REPIGGLE_PROFILE");
    if (!env || std::sscanf(env, "%lf,%lf", &g_start, &g_secs) != 2 || g_secs <= 0) {
      g_state = 3;
      return;
    }
    g_wall = std::strstr(env, "wall") != nullptr;
    g_t0 = std::chrono::steady_clock::now();
    g_state = 1;
    return;
  }
  const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - g_t0).count();
  if (g_state == 1 && t >= g_start) {
    g_sample_t0 = std::chrono::steady_clock::now();
    g_state = StartSampling() ? 2 : 3;
    std::fprintf(stderr, "[RP-PROFILE] %s\n", g_state == 2 ? "sampling" : "could not start");
  } else if (g_state == 2 && t >= g_start + g_secs) {
    StopAndWrite();
    g_state = 3;
  }
}

#else
void ProfileTick() {}
#endif
