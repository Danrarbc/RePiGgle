// The game's debug printf (PEGGLE_FN_DEBUG_PRINTF in variant.h) is an empty
// function in the shipped build. With REPIGGLE_GAME_LOG=1 this override formats its message
// and prints it to stderr with a "[game]" prefix. Formatting handles the
// conversions the game uses: %d %i %u %x %X %c %s %%, with optional
// flags/width/precision; arguments come from r4-r10.

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include <rex/hook.h>

#include "generated/default/peggle_init.h"
#include "variant.h"

namespace {

bool Enabled() {
  static const bool on = std::getenv("REPIGGLE_GAME_LOG") != nullptr;
  return on;
}

bool IsGuest(uint32_t addr) { return addr >= 0x10000u && addr < 0xF0000000u; }

std::string GuestString(const uint8_t* base, uint32_t addr, size_t max = 512) {
  if (!IsGuest(addr)) return "(null)";
  const char* s = reinterpret_cast<const char*>(base + addr);
  return std::string(s, strnlen(s, max));
}

}  // namespace

extern "C" REX_FUNC(PEGGLE_GUEST_FN(PEGGLE_FN_DEBUG_PRINTF)) {
  REX_FUNC_PROLOGUE();
  if (!Enabled()) return;
  const uint32_t args[] = {ctx.r4.u32, ctx.r5.u32, ctx.r6.u32, ctx.r7.u32,
                           ctx.r8.u32, ctx.r9.u32, ctx.r10.u32};
  size_t next = 0;
  const std::string fmt = GuestString(base, ctx.r3.u32);
  std::string out;
  for (size_t i = 0; i < fmt.size(); ++i) {
    if (fmt[i] != '%') {
      out += fmt[i];
      continue;
    }
    size_t j = i + 1;
    while (j < fmt.size() && std::strchr("-+ #0123456789.", fmt[j])) ++j;
    if (j >= fmt.size()) break;
    const char conv = fmt[j];
    const std::string spec = fmt.substr(i, j - i);
    char buf[64];
    if (conv == '%') {
      out += '%';
    } else if (next < 7) {
      const uint32_t v = args[next++];
      switch (conv) {
        case 'd': case 'i':
          std::snprintf(buf, sizeof buf, (spec + "d").c_str(), static_cast<int32_t>(v));
          out += buf;
          break;
        case 'u': case 'x': case 'X': case 'c':
          std::snprintf(buf, sizeof buf, (spec + conv).c_str(), v);
          out += buf;
          break;
        case 's':
          out += GuestString(base, v);
          break;
        default:
          out += spec + conv;
          break;
      }
    }
    i = j;
  }
  while (!out.empty() && out.back() == '\n') out.pop_back();
  std::fprintf(stderr, "[game] %s\n", out.c_str());
}
