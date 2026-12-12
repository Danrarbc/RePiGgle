// Cheats, as the F1 menu sees them. Each cheat is a cvar, so it can also be
// switched on from the command line (--infinite_balls=true). Cheats always
// start off and are never saved.

#pragma once

namespace peggle::cheats {

struct Toggle {
  const char* label;
  bool (*get)();
  void (*set)(bool);
};

// The on/off cheats, in menu order.
const Toggle* Toggles(int* count);

bool AnyActive();
void ResetAll();

}  // namespace peggle::cheats
