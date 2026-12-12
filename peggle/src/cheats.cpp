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

#include <cstdint>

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

const peggle::cheats::Toggle kToggles[] = {
    {"Infinite balls", GetInfiniteBalls, SetInfiniteBalls},
};

}  // namespace

namespace peggle::cheats {

const Toggle* Toggles(int* count) {
  *count = static_cast<int>(sizeof(kToggles) / sizeof(kToggles[0]));
  return kToggles;
}

bool AnyActive() {
  for (const auto& t : kToggles) {
    if (t.get()) return true;
  }
  return false;
}

void ResetAll() {
  for (const auto& t : kToggles) t.set(false);
}

}  // namespace peggle::cheats

extern "C" REX_FUNC(PEGGLE_GUEST_FN(PEGGLE_FN_SHOT_TAKES_BALL)) {
  REX_FUNC_PROLOGUE();
  const uint32_t self = ctx.r3.u32;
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
