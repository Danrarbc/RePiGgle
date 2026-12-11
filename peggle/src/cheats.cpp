// Cheats.
//
// Infinite balls: start with --infinite_balls=true.
//
// Ball counts are a per-player array of big-endian u32 at +0x1A4 in the
// board logic object (vtable 0x8203361C, Sexy::LogicMgr), indexed by the
// current player at +0x14C (two players in Duel). The only decrement on a
// shot is in sub_8227D8C8 (r3 = this), found with a hardware watchpoint:
//   lwz r11,332(r31); addi r11,r11,105; rlwinm r11,r11,2,0,29
//   lwzx r10,r11,r31; addi r10,r10,-1; stwx r10,r11,r31
// The override lets the original run and puts the count back when that call
// took exactly one ball. The function compares the new count with 0 right
// after the decrement; since the count is restored after every shot it stays
// at its starting value and never gets near that "out of balls" path.

#include <cstdint>

#include <rex/cvar.h>
#include <rex/hook.h>

#include "generated/default/peggle_init.h"

REXCVAR_DEFINE_BOOL(infinite_balls, false, "Cheats",
                    "Never use up a ball: the ball count stays where it is after a shot");

DECLARE_REX_FUNC(sub_8227D8C8);

namespace {

constexpr uint32_t kBallCounts = 0x1A4;
constexpr uint32_t kCurrentPlayer = 0x14C;
constexpr uint32_t kMaxPlayers = 4;

bool IsGuestHeap(uint32_t addr) {
  return addr >= 0x30000000u && addr < 0x80000000u;
}

}  // namespace

extern "C" REX_FUNC(sub_8227D8C8) {
  REX_FUNC_PROLOGUE();
  const uint32_t self = ctx.r3.u32;
  uint32_t slot = 0;
  uint32_t before = 0;
  if (REXCVAR_GET(infinite_balls) && IsGuestHeap(self)) {
    const uint32_t player = REX_LOAD_U32(self + kCurrentPlayer);
    if (player < kMaxPlayers) {
      slot = self + kBallCounts + player * 4;
      before = REX_LOAD_U32(slot);
    }
  }

  __imp__sub_8227D8C8(ctx, base);

  if (slot != 0 && before > 0 && REX_LOAD_U32(slot) == before - 1) {
    REX_STORE_U32(slot, before);
  }
}
