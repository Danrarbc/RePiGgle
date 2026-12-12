// Cheats, as the F1 menu sees them. The on/off cheats are cvars, so they can
// also be switched on from the command line (--infinite_balls=true). Cheats
// always start off and are never saved.

#pragma once

#include <cstdint>
#include <string>

#include <rex/hook.h>

namespace peggle::cheats {

struct Toggle {
  const char* label;
  bool (*get)();
  void (*set)(bool);
};

// One-shot cheats: a menu row with a button.
struct Action {
  const char* label;
  const char* button;
  void (*run)();
};

// The on/off cheats, in menu order.
const Toggle* Toggles(int* count);
// The one-shot cheats, in menu order, shown after the toggles.
const Action* Actions(int* count);

bool AnyActive();
void ResetAll();

// A short message for the cheats badge ("Enter a level first"), or empty
// once it has been shown for a couple of seconds.
std::string Status();

// Called once a frame on the game's main thread, from inside the game's
// controller poll; runs one-shot cheats that were requested from the menu.
void OnGuestFrame(PPCContext& ctx, uint8_t* base);

}  // namespace peggle::cheats
