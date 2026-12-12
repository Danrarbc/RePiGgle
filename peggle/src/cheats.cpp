// Cheats.
//
// Cheats are switched in the F1 menu (menu.cpp) or from the command line.
//
// Infinite balls (--infinite_balls=true):
//
// Ball counts are a per-player array of big-endian u32 in the board logic
// object (Sexy::LogicMgr), indexed by the current player (two players in
// Duel). The only decrement on a shot is in one LogicMgr method (r3 = this),
// found with a hardware watchpoint in the base game:
//   lwz r11,332(r31); addi r11,r11,105; rlwinm r11,r11,2,0,29
//   lwzx r10,r11,r31; addi r10,r10,-1; stwx r10,r11,r31
// Title Update 3 has the same method with the object's fields moved; the
// function and offsets for each version are in variant.h.
//
// The override lets the original run and puts the count back when that call
// took exactly one ball. The function compares the new count with 0 right
// after the decrement; since the count is restored after every shot it stays
// at its starting value and never gets near that "out of balls" path.
//
// Beat level instantly (F1 menu, base game so far):
//
// The orange pegs still on the board are a std::set in the logic object (the
// set at +1140, its size at +1148 is the "orange pegs left" number the game
// shows). A tree node is {left, parent, right, value, colour (u8 +16), is-nil
// (u8 +17)}; the value is the peg's physics object, whose +208 is the peg.
// When the ball hits an orange peg the game's hit handler (sub_82282C88)
// lights the peg (sub_8214D0E0(peg, 1), sub_82136D00(peg, 0)), takes a
// reference on the physics object (+4), erases it from the set
// (sub_82156B40(set, &obj)) and drops the reference (sub_8214D1E0(obj)). The
// cheat does the same for every peg in the set, from the game's main thread,
// so the board ends up exactly as if the ball had just hit them all.
//
// There is no per-frame logic method to run it from, so it runs inside the
// game's controller poll (menu.cpp calls OnGuestFrame) on the logic object
// last seen by a logic method, after checking that object's vtable.

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <vector>

#include <rex/cvar.h>
#include <rex/hook.h>

#include "cheats.h"
#include "generated/default/peggle_init.h"
#include "variant.h"

REXCVAR_DEFINE_BOOL(infinite_balls, false, "Cheats",
                    "Never use up a ball: the ball count stays where it is after a shot");

namespace {

constexpr uint32_t kMaxPlayers = 4;

bool IsGuestHeap(uint32_t addr) {
  return addr >= 0x30000000u && addr < 0x80000000u;
}

bool GetInfiniteBalls() { return REXCVAR_GET(infinite_balls); }
void SetInfiniteBalls(bool on) { REXCVAR_SET(infinite_balls, on); }

std::atomic<bool> g_beat_level_requested{false};
void RequestBeatLevel() { g_beat_level_requested.store(true); }

const peggle::cheats::Toggle kToggles[] = {
    {"Infinite balls", GetInfiniteBalls, SetInfiniteBalls},
};

const peggle::cheats::Action kActions[] = {
    {"Beat level instantly", "Clear orange pegs", RequestBeatLevel},
};

std::mutex g_status_mutex;
std::string g_status;
std::chrono::steady_clock::time_point g_status_until;

void SetStatus(const char* text) {
  std::lock_guard lock(g_status_mutex);
  g_status = text;
  g_status_until = std::chrono::steady_clock::now() + std::chrono::milliseconds(2500);
  std::fprintf(stderr, "[cheats] %s\n", text);
}

// The board logic object, as last passed to one of its methods.
std::atomic<uint32_t> g_logic{0};


// Debugging: REPIGGLE_LOGIC_DUMP=<dir> writes the first 4 KiB of the board
// logic object to <dir>/shotN.bin at each shot.
void DumpLogic(uint8_t* base, uint32_t self) {
  static const char* dir = std::getenv("REPIGGLE_LOGIC_DUMP");
  static int n = 0;
  if (!dir || !*dir || !IsGuestHeap(self)) return;
  char path[512];
  std::snprintf(path, sizeof path, "%s/shot%02d.bin", dir, n++);
  if (FILE* f = std::fopen(path, "wb")) {
    std::fwrite(base + self, 1, 4096, f);
    std::fclose(f);
  }
  std::fprintf(stderr, "[cheats] logic object 0x%08X -> %s\n", self, path);
}

#if PEGGLE_HAS_BEAT_LEVEL

bool IsLiveLogic(uint8_t* base, uint32_t logic) {
  return IsGuestHeap(logic) && REX_LOAD_U32(logic) == peggle::variant::kLogicVtable;
}

DECLARE_REX_FUNC(PEGGLE_FN_PEG_LIGHT);
DECLARE_REX_FUNC(PEGGLE_FN_PEG_HIT_STATE);
DECLARE_REX_FUNC(PEGGLE_FN_SET_ERASE);
DECLARE_REX_FUNC(PEGGLE_FN_OBJ_RELEASE);

// MSVC std::set node: left, parent, right, value, colour, is-nil.
constexpr uint32_t kNodeLeft = 0, kNodeParent = 4, kNodeRight = 8, kNodeValue = 12;
constexpr uint32_t kNodeIsNil = 17;
constexpr uint32_t kPegTypeOrange = 2;

bool IsNil(uint8_t* base, uint32_t node) { return REX_LOAD_U8(node + kNodeIsNil) != 0; }

// In-order walk of a std::set<T*> at `set`, giving its values.
bool CollectSet(uint8_t* base, uint32_t set, std::vector<uint32_t>* out) {
  const uint32_t head = REX_LOAD_U32(set + 4);
  const uint32_t size = REX_LOAD_U32(set + 8);
  if (!IsGuestHeap(head) || size > 1000) return false;
  uint32_t node = REX_LOAD_U32(head + kNodeLeft);  // leftmost
  while (node != head) {
    if (!IsGuestHeap(node) || out->size() > size) return false;
    out->push_back(REX_LOAD_U32(node + kNodeValue));
    uint32_t right = REX_LOAD_U32(node + kNodeRight);
    if (!IsNil(base, right)) {
      node = right;
      for (uint32_t l = REX_LOAD_U32(node + kNodeLeft); !IsNil(base, l);
           l = REX_LOAD_U32(node + kNodeLeft)) {
        node = l;
      }
    } else {
      uint32_t parent = REX_LOAD_U32(node + kNodeParent);
      while (!IsNil(base, parent) && node == REX_LOAD_U32(parent + kNodeRight)) {
        node = parent;
        parent = REX_LOAD_U32(node + kNodeParent);
      }
      node = parent;
    }
  }
  return out->size() == size;
}

// Calls a guest function on a copy of the context, with its stack frame well
// below the caller's.
template <typename Fn>
uint32_t CallGuest(const PPCContext& ctx, uint8_t* base, Fn fn, uint32_t r3, uint32_t r4) {
  PPCContext sub = ctx;
  sub.r1.u64 = ctx.r1.u32 - 0x400u;
  sub.r3.u64 = r3;
  sub.r4.u64 = r4;
  fn(sub, base);
  return sub.r3.u32;
}

void BeatLevel(PPCContext& ctx, uint8_t* base) {
  const uint32_t logic = g_logic.load();
  if (!IsLiveLogic(base, logic)) {
    SetStatus("Enter a level first");
    return;
  }
  const uint32_t set = logic + peggle::variant::kOrangeSet;
  std::vector<uint32_t> objs;
  if (!CollectSet(base, set, &objs)) {
    SetStatus("Couldn't read the orange pegs");
    return;
  }
  if (objs.empty()) {
    SetStatus("No orange pegs left");
    return;
  }
  // Guest memory for the erase key: below the caller's frame, above ours.
  const uint32_t key = ctx.r1.u32 - 0x100u;
  int cleared = 0;
  for (uint32_t obj : objs) {
    if (!IsGuestHeap(obj)) continue;
    const uint32_t peg = REX_LOAD_U32(obj + peggle::variant::kPhysPeg);
    if (!IsGuestHeap(peg) || REX_LOAD_U32(peg + peggle::variant::kPegType) != kPegTypeOrange) {
      continue;
    }
    CallGuest(ctx, base, PEGGLE_FN_PEG_LIGHT, peg, 1);
    CallGuest(ctx, base, PEGGLE_FN_PEG_HIT_STATE, peg, 0);
    REX_STORE_U32(obj + 4, REX_LOAD_U32(obj + 4) + 1);
    REX_STORE_U32(key, obj);
    CallGuest(ctx, base, PEGGLE_FN_SET_ERASE, set, key);
    CallGuest(ctx, base, PEGGLE_FN_OBJ_RELEASE, obj, 0);
    ++cleared;
  }
  char msg[96];
  std::snprintf(msg, sizeof msg, "Cleared %d orange peg%s (%u left)", cleared,
                cleared == 1 ? "" : "s", REX_LOAD_U32(set + 8));
  SetStatus(msg);
}

#endif  // PEGGLE_HAS_BEAT_LEVEL

}  // namespace

namespace peggle::cheats {

const Toggle* Toggles(int* count) {
  *count = static_cast<int>(sizeof(kToggles) / sizeof(kToggles[0]));
  return kToggles;
}

const Action* Actions(int* count) {
  *count = static_cast<int>(sizeof(kActions) / sizeof(kActions[0]));
  return kActions;
}

bool AnyActive() {
  for (const auto& t : kToggles) {
    if (t.get()) return true;
  }
  return false;
}

void ResetAll() {
  for (const auto& t : kToggles) t.set(false);
  g_beat_level_requested.store(false);
  SetStatus("All cheats reset to OFF");
}

std::string Status() {
  std::lock_guard lock(g_status_mutex);
  if (std::chrono::steady_clock::now() > g_status_until) return {};
  return g_status;
}

void OnGuestFrame(PPCContext& ctx, uint8_t* base) {
  if (!g_beat_level_requested.exchange(false)) return;
#if PEGGLE_HAS_BEAT_LEVEL
  BeatLevel(ctx, base);
#else
  (void)ctx;
  (void)base;
  SetStatus("Not available in this version yet");
#endif
}

}  // namespace peggle::cheats

// Logic methods that run during a level (r3 = the logic object); they only
// note which object is live.
#ifdef PEGGLE_FN_LOGIC_TURN_A
extern "C" REX_FUNC(PEGGLE_GUEST_FN(PEGGLE_FN_LOGIC_TURN_A)) {
  g_logic.store(ctx.r3.u32);
  PEGGLE_GUEST_IMP(PEGGLE_FN_LOGIC_TURN_A)(ctx, base);
}
#endif
#ifdef PEGGLE_FN_LOGIC_TURN_B
extern "C" REX_FUNC(PEGGLE_GUEST_FN(PEGGLE_FN_LOGIC_TURN_B)) {
  g_logic.store(ctx.r3.u32);
  PEGGLE_GUEST_IMP(PEGGLE_FN_LOGIC_TURN_B)(ctx, base);
}
#endif

extern "C" REX_FUNC(PEGGLE_GUEST_FN(PEGGLE_FN_SHOT_TAKES_BALL)) {
  REX_FUNC_PROLOGUE();
  const uint32_t self = ctx.r3.u32;
  g_logic.store(self);
  DumpLogic(base, self);
  uint32_t slot = 0;
  uint32_t before = 0;
  if (REXCVAR_GET(infinite_balls) && IsGuestHeap(self)) {
    const uint32_t player = REX_LOAD_U32(self + peggle::variant::kCurrentPlayer);
    if (player < kMaxPlayers) {
      slot = self + peggle::variant::kBallCounts + player * 4;
      before = REX_LOAD_U32(slot);
    }
  }

  PEGGLE_GUEST_IMP(PEGGLE_FN_SHOT_TAKES_BALL)(ctx, base);

  if (slot != 0 && before > 0 && REX_LOAD_U32(slot) == before - 1) {
    REX_STORE_U32(slot, before);
  }
}
