// Per-game-version addresses and offsets.
//
// A recompiled binary runs only the executable it was generated from, so
// each variant (base/, tu3/) is its own build and PEGGLE_TU3 says which one
// this is. Guest functions that code here overrides, and the object offsets
// it reads, move between versions: every one of them lives here, found in
// each version by the same code pattern.
//
// PEGGLE_GUEST_FN(NAME) gives the generated function, PEGGLE_GUEST_IMP(NAME)
// the original implementation that an override calls.

#pragma once

#include <cstdint>

#ifndef PEGGLE_TU3
#error "PEGGLE_TU3 must be defined (0 = base game, 1 = Title Update 3)"
#endif

#if PEGGLE_TU3

namespace peggle::variant {
inline constexpr const char* kName = "Title Update 3";
inline constexpr bool kNeedsTitleUpdate = true;
// Board logic object (Sexy::LogicMgr): current player and per-player ball
// counts. The shot decrement: lwz rA,464(this); addi rA,rA,141; slwi 2;
// lwzx; addi -1; stwx.
inline constexpr uint32_t kCurrentPlayer = 0x1D0;
inline constexpr uint32_t kBallCounts = 0x234;
}  // namespace peggle::variant

// Takes a ball on each shot (r3 = LogicMgr).
#define PEGGLE_FN_SHOT_TAKES_BALL sub_822C4110
// The game's debug printf: an empty function in the shipped build.
#define PEGGLE_FN_DEBUG_PRINTF sub_8265ECB8
#define PEGGLE_HAS_BEAT_LEVEL 0

#else

namespace peggle::variant {
inline constexpr const char* kName = "the base game";
inline constexpr bool kNeedsTitleUpdate = false;
// The shot decrement: lwz rA,332(this); addi rA,rA,105; slwi 2; lwzx;
// addi -1; stwx.
inline constexpr uint32_t kCurrentPlayer = 0x14C;
inline constexpr uint32_t kBallCounts = 0x1A4;
}  // namespace peggle::variant

#define PEGGLE_FN_SHOT_TAKES_BALL sub_8227D8C8
#define PEGGLE_FN_DEBUG_PRINTF sub_825C5C18

// Beat level instantly (see cheats.cpp).
#define PEGGLE_HAS_BEAT_LEVEL 1
namespace peggle::variant {
inline constexpr uint32_t kLogicVtable = 0x8203361C;
inline constexpr uint32_t kOrangeSet = 1140;  // std::set of orange pegs left
inline constexpr uint32_t kPhysPeg = 208;     // physics object -> peg
inline constexpr uint32_t kPegType = 16;      // 2 = orange
}  // namespace peggle::variant
#define PEGGLE_FN_PEG_LIGHT sub_8214D0E0
#define PEGGLE_FN_PEG_HIT_STATE sub_82136D00
#define PEGGLE_FN_SET_ERASE sub_82156B40
#define PEGGLE_FN_OBJ_RELEASE sub_8214D1E0
// Logic methods run at each turn (r3 = the logic object).
#define PEGGLE_FN_LOGIC_TURN_A sub_82284758
#define PEGGLE_FN_LOGIC_TURN_B sub_82273800

#endif

#define PEGGLE_GUEST_FN_(name) name
#define PEGGLE_GUEST_FN(macro) PEGGLE_GUEST_FN_(macro)
#define PEGGLE_GUEST_IMP_(name) __imp__##name
#define PEGGLE_GUEST_IMP(macro) PEGGLE_GUEST_IMP_(macro)
