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

// Direct3D functions the native renderer hooks (same code as the base game's,
// matched instruction for instruction).
#define PEGGLE_FN_D3D_DRAW_UP sub_8243B2A0
#define PEGGLE_FN_D3D_SET_VIEWPORT sub_82437008
#define PEGGLE_FN_D3D_SET_RENDER_TARGET sub_82437138
#define PEGGLE_FN_D3D_CLEAR sub_82439450
#define PEGGLE_FN_D3D_RESOLVE sub_8243D640
#define PEGGLE_FN_D3D_PRESENT sub_82442BD8
// The startup intro video (PopCap logo): the startup routine calls this once
// per video frame and loops until it returns kVideoEnded.
#define PEGGLE_FN_VIDEO_FRAME sub_8247CC40
namespace peggle::variant {
inline constexpr uint32_t kIntroVideoFrameReturn = 0x8222B9A4;
}  // namespace peggle::variant
namespace peggle::variant {
inline constexpr uint32_t kFrameResolveReturn = 0x8268AF54;
}  // namespace peggle::variant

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

// Direct3D functions the native renderer hooks (native/native_hooks.cpp):
// DrawPrimitiveUP(dev, prim, count, verts, stride), SetViewport(dev, vp*),
// SetRenderTarget(dev, index, surface), Clear(dev, count, rects, flags,
// colour), the resolve worker (dev, flags, rect, dest texture) and Present.
#define PEGGLE_FN_D3D_DRAW_UP sub_823B04F0
#define PEGGLE_FN_D3D_SET_VIEWPORT sub_823AC258
#define PEGGLE_FN_D3D_SET_RENDER_TARGET sub_823AC388
#define PEGGLE_FN_D3D_CLEAR sub_823AE6A0
#define PEGGLE_FN_D3D_RESOLVE sub_823B2890
#define PEGGLE_FN_D3D_PRESENT sub_823B7E28
// The startup intro video (PopCap logo): the startup routine calls this once
// per video frame and loops until it returns kVideoEnded.
#define PEGGLE_FN_VIDEO_FRAME sub_823F1E50
namespace peggle::variant {
inline constexpr uint32_t kIntroVideoFrameReturn = 0x821EA80C;
}  // namespace peggle::variant
namespace peggle::variant {
// Return address of the engine's once-a-frame resolve into a front buffer
// (in its present wrapper, sub_825ECD98).
inline constexpr uint32_t kFrameResolveReturn = 0x825ECDF4;
}  // namespace peggle::variant

#endif

// Direct3D device layout (the same in both versions): vertex constants at
// dev+1920, RB_BLENDCONTROL0 at dev+10552, the texture object of sampler
// stage 0 at dev+12544, the current pixel shader object at dev+12692.
namespace peggle::variant {
inline constexpr uint32_t kDevVsConst = 1920;
inline constexpr uint32_t kDevPsConst = 6016;  // pixel shader constants c0-c255 (after the VS ones)
inline constexpr uint32_t kDevBlend = 10552;
inline constexpr uint32_t kDevTexture0 = 12544;
inline constexpr uint32_t kDevPixelShader = 12692;
}  // namespace peggle::variant

#define PEGGLE_GUEST_FN_(name) name
#define PEGGLE_GUEST_FN(macro) PEGGLE_GUEST_FN_(macro)
#define PEGGLE_GUEST_IMP_(name) __imp__##name
#define PEGGLE_GUEST_IMP(macro) PEGGLE_GUEST_IMP_(macro)
