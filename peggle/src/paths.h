// Shared host paths.

#pragma once

#include <cstdlib>
#include <filesystem>

namespace peggle {

// The SDK's user data folder for this app (saves, DLC, settings): the app name
// "repiggle" under $XDG_DATA_HOME, or ~/.local/share.
inline std::filesystem::path DataRoot() {
  if (const char* xdg = std::getenv("XDG_DATA_HOME"); xdg && *xdg) {
    return std::filesystem::path(xdg) / "repiggle";
  }
  const char* home = std::getenv("HOME");
  return std::filesystem::path(home ? home : ".") / ".local/share/repiggle";
}

}  // namespace peggle
