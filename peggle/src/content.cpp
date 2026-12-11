// Downloadable content (Peggle Nights).
//
// The SDK's content enumerator hands the game one item for the Nights
// package, but the record it writes is garbage (device 0, type 0, host
// pointers where the names should be), so the game can't recognise it. This
// file answers the game's content listing itself: XamContentCreateEnumerator
// still goes to the SDK (for the handle), and XamEnumerate on that handle
// writes XCONTENT_DATA records built from the package folders in
//   <data root>/0000000000000000/<title id>/<content type>/<package>/
// Mounting (XamContentCreateEx) is left to the SDK, which finds the package
// from the record's device, type and file name. Each listed package also gets
// a licence header (see EnsureLicenceHeader) so the game counts it as bought.
//
// Every call is logged to stderr with a "[content]" prefix: the SDK's own
// logging is compiled out of release builds.

#include <dlfcn.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include <rex/hook.h>
#include <rex/system/kernel_state.h>

namespace {

using ImportFn = void (*)(PPCContext&, uint8_t*);

constexpr uint32_t kTitleId = 0x58410889;
constexpr uint32_t kDeviceHdd = 1;
constexpr uint32_t kErrorIoPending = 0x3E5;
constexpr uint32_t kErrorNoMoreFiles = 0x12;

// XCONTENT_DATA: device id, content type, display name (128 UTF-16BE), file
// name (42 chars), 2 bytes padding.
constexpr uint32_t kContentDataSize = 0x134;
constexpr uint32_t kContentDisplayName = 0x08;
constexpr uint32_t kContentFileName = 0x108;

uint32_t BE32(const uint8_t* base, uint32_t addr) {
  uint32_t v;
  std::memcpy(&v, base + addr, 4);
  return __builtin_bswap32(v);
}

void StoreBE32(uint8_t* base, uint32_t addr, uint32_t value) {
  value = __builtin_bswap32(value);
  std::memcpy(base + addr, &value, 4);
}

bool IsGuest(uint32_t addr) { return addr >= 0x10000u && addr < 0xF0000000u; }

ImportFn Original(const char* name) {
  auto fn = reinterpret_cast<ImportFn>(dlsym(RTLD_NEXT, name));
  if (!fn) std::fprintf(stderr, "[content] %s: SDK export not found\n", name);
  return fn;
}

std::filesystem::path DataRoot() {
  if (const char* xdg = std::getenv("XDG_DATA_HOME"); xdg && *xdg) {
    return std::filesystem::path(xdg) / "repiggle";
  }
  const char* home = std::getenv("HOME");
  return std::filesystem::path(home ? home : ".") / ".local/share/repiggle";
}

// Package folder names for one content type, common (xuid 0) content only:
// that's where docs/SETUP.md puts the Nights package.
std::vector<std::string> ListPackages(uint32_t content_type) {
  char sub[64];
  std::snprintf(sub, sizeof sub, "0000000000000000/%08X/%08X", kTitleId, content_type);
  std::vector<std::string> names;
  std::error_code ec;
  for (const auto& entry : std::filesystem::directory_iterator(DataRoot() / sub, ec)) {
    if (entry.is_directory(ec)) names.push_back(entry.path().filename().string());
  }
  std::sort(names.begin(), names.end());
  return names;
}

struct Enumeration {
  uint32_t content_type = 0;
  uint32_t items_per_enumerate = 0;
  std::vector<std::string> packages;
  size_t next = 0;
};

std::mutex g_mutex;
std::unordered_map<uint32_t, Enumeration> g_enums;

void WriteContentData(uint8_t* base, uint32_t addr, uint32_t content_type,
                      const std::string& name) {
  std::memset(base + addr, 0, kContentDataSize);
  StoreBE32(base, addr, kDeviceHdd);
  StoreBE32(base, addr + 4, content_type);
  for (size_t i = 0; i < name.size() && i < 127; ++i) {
    base[addr + kContentDisplayName + i * 2 + 1] = static_cast<uint8_t>(name[i]);
  }
  std::memcpy(base + addr + kContentFileName, name.data(), std::min<size_t>(name.size(), 42));
}

// The SDK reports a package's licence from <package>.header in
//   <data root>/0000000000000000/<title id>/Headers/<content type>/
// (an XCONTENT_AGGREGATE_DATA record, then the licence mask), and reports 0
// when there is none: the game then treats the DLC as not bought. Write one
// with a full licence for any package that lacks it.
constexpr uint32_t kAggregateDataSize = 0x148;
constexpr uint32_t kAggregateTitleId = 0x140;

void EnsureLicenceHeader(uint32_t content_type, const std::string& name) {
  char sub[64];
  std::snprintf(sub, sizeof sub, "0000000000000000/%08X/Headers/%08X", kTitleId, content_type);
  const auto dir = DataRoot() / sub;
  const auto path = dir / (name + ".header");
  std::error_code ec;
  if (std::filesystem::exists(path, ec)) return;
  std::vector<uint8_t> data(kAggregateDataSize + 4, 0);
  WriteContentData(data.data(), 0, content_type, name);
  StoreBE32(data.data(), kAggregateTitleId, kTitleId);
  const uint32_t licence = 0xFFFFFFFFu;  // read back in host byte order
  std::memcpy(data.data() + kAggregateDataSize, &licence, 4);
  std::filesystem::create_directories(dir, ec);
  if (FILE* f = std::fopen(path.c_str(), "wb")) {
    std::fwrite(data.data(), 1, data.size(), f);
    std::fclose(f);
    std::fprintf(stderr, "[content] wrote licence header %s\n", path.c_str());
  }
}

}  // namespace

extern "C" REX_FUNC(__imp__XamContentCreateEnumerator) {
  static ImportFn orig = Original("__imp__XamContentCreateEnumerator");
  const uint32_t user = ctx.r3.u32, device = ctx.r4.u32, type = ctx.r5.u32;
  const uint32_t items = ctx.r7.u32, handle_ptr = ctx.r9.u32;
  orig(ctx, base);
  const uint32_t result = ctx.r3.u32;
  const uint32_t handle = IsGuest(handle_ptr) ? BE32(base, handle_ptr) : 0;
  size_t found = 0;
  if (result == 0 && handle && (device == 0 || device == kDeviceHdd)) {
    Enumeration e;
    e.content_type = type;
    e.items_per_enumerate = items;
    e.packages = ListPackages(type);
    for (const auto& name : e.packages) EnsureLicenceHeader(type, name);
    found = e.packages.size();
    std::lock_guard lock(g_mutex);
    g_enums[handle] = std::move(e);
  }
  std::fprintf(stderr,
               "[content] CreateEnumerator user=%u device=%08X type=%08X items=%u"
               " -> result=%08X handle=%08X packages=%zu\n",
               user, device, type, items, result, handle, found);
}

extern "C" REX_FUNC(__imp__XamEnumerate) {
  static ImportFn orig = Original("__imp__XamEnumerate");
  const uint32_t handle = ctx.r3.u32, buffer = ctx.r5.u32, length = ctx.r6.u32;
  const uint32_t returned_ptr = ctx.r7.u32, overlapped = ctx.r8.u32;

  std::unique_lock lock(g_mutex);
  auto it = g_enums.find(handle);
  if (it == g_enums.end()) {
    lock.unlock();
    orig(ctx, base);
    return;
  }
  Enumeration& e = it->second;
  uint32_t count = 0;
  const uint32_t room = std::min(e.items_per_enumerate, length / kContentDataSize);
  while (count < room && e.next < e.packages.size()) {
    const std::string& name = e.packages[e.next++];
    WriteContentData(base, buffer + count * kContentDataSize, e.content_type, name);
    std::fprintf(stderr, "[content]   item type=%08X file=\"%s\"\n", e.content_type, name.c_str());
    ++count;
  }
  lock.unlock();

  const uint32_t result = count ? 0 : kErrorNoMoreFiles;
  std::fprintf(stderr, "[content] Enumerate handle=%08X -> result=%08X items=%u\n", handle, result,
               count);
  if (IsGuest(overlapped)) {
    REX_KERNEL_STATE()->CompleteOverlappedImmediateEx(
        overlapped, result, result ? (0x80070000u | result) : 0, count);
    ctx.r3.u64 = kErrorIoPending;
  } else {
    if (IsGuest(returned_ptr)) StoreBE32(base, returned_ptr, count);
    ctx.r3.u64 = result;
  }
}

extern "C" REX_FUNC(__imp__XamContentCreateEx) {
  static ImportFn orig = Original("__imp__XamContentCreateEx");
  const uint32_t root = ctx.r4.u32, data = ctx.r5.u32, flags = ctx.r6.u32;
  char root_name[32] = {};
  char file_name[43] = {};
  uint32_t device = 0, type = 0;
  if (IsGuest(root)) std::strncpy(root_name, reinterpret_cast<const char*>(base + root), 31);
  if (IsGuest(data)) {
    device = BE32(base, data);
    type = BE32(base, data + 4);
    std::memcpy(file_name, base + data + kContentFileName, 42);
  }
  const uint32_t license_ptr = ctx.r8.u32;
  orig(ctx, base);
  if (IsGuest(license_ptr)) {
    // The SDK completes the mount asynchronously; log the licence mask it
    // reports once it has had time to land.
    std::thread([base, license_ptr] {
      std::this_thread::sleep_for(std::chrono::seconds(1));
      std::fprintf(stderr, "[content] CreateEx licence mask=%08X\n", BE32(base, license_ptr));
    }).detach();
  }
  std::fprintf(stderr,
               "[content] CreateEx root=\"%s\" device=%08X type=%08X file=\"%s\" flags=%08X"
               " -> result=%08X\n",
               root_name, device, type, file_name, flags, ctx.r3.u32);
}

extern "C" REX_FUNC(__imp__XamContentGetLicenseMask) {
  static ImportFn orig = Original("__imp__XamContentGetLicenseMask");
  const uint32_t mask_ptr = ctx.r3.u32;
  orig(ctx, base);
  std::fprintf(stderr, "[content] GetLicenseMask -> result=%08X mask=%08X\n", ctx.r3.u32,
               IsGuest(mask_ptr) ? BE32(base, mask_ptr) : 0);
}

// File opens, logged with REPIGGLE_LOG_FILES=1 ("[file]" prefix), to see what
// the game reads from the mounted package.
namespace {

bool LogFiles() {
  static const bool on = std::getenv("REPIGGLE_LOG_FILES") != nullptr;
  return on;
}

// X_OBJECT_ATTRIBUTES: root directory, PANSI_STRING name (u16 length,
// u16 max, u32 buffer).
std::string ObjectName(const uint8_t* base, uint32_t attrs) {
  if (!IsGuest(attrs)) return {};
  const uint32_t str = BE32(base, attrs + 4);
  if (!IsGuest(str)) return {};
  const uint16_t len = static_cast<uint16_t>(base[str] << 8 | base[str + 1]);
  const uint32_t buf = BE32(base, str + 4);
  if (!IsGuest(buf)) return {};
  return std::string(reinterpret_cast<const char*>(base + buf), len);
}

void LogFileCall(PPCContext& ctx, uint8_t* base, const char* name, uint32_t attrs_reg_value) {
  static ImportFn create = Original("__imp__NtCreateFile");
  static ImportFn open = Original("__imp__NtOpenFile");
  static ImportFn query = Original("__imp__NtQueryFullAttributesFile");
  const std::string path = LogFiles() ? ObjectName(base, attrs_reg_value) : std::string();
  if (name[2] == 'C') create(ctx, base);
  else if (name[2] == 'O') open(ctx, base);
  else query(ctx, base);
  if (LogFiles()) std::fprintf(stderr, "[file] %s \"%s\" -> %08X\n", name, path.c_str(), ctx.r3.u32);
}

}  // namespace

extern "C" REX_FUNC(__imp__NtCreateFile) { LogFileCall(ctx, base, "NtCreateFile", ctx.r5.u32); }
extern "C" REX_FUNC(__imp__NtOpenFile) { LogFileCall(ctx, base, "NtOpenFile", ctx.r5.u32); }
extern "C" REX_FUNC(__imp__NtQueryFullAttributesFile) {
  LogFileCall(ctx, base, "NtQueryFullAttributesFile", ctx.r3.u32);
}

// Installing DLC packages.
//
// The SDK mounts content only from extracted folders, but it can extract an
// STFS package (CON/LIVE/PIRS) itself, writing the licence header from the
// package's own licence entries. Do that at startup for every package in
// <game folder>/dlc/ that isn't installed yet, so a player can drop the
// downloaded file in instead of extracting it by hand.

namespace {

bool IsStfsPackage(const std::filesystem::path& path) {
  char magic[4] = {};
  FILE* f = std::fopen(path.c_str(), "rb");
  if (!f) return false;
  const size_t n = std::fread(magic, 1, 4, f);
  std::fclose(f);
  return n == 4 && (!std::memcmp(magic, "LIVE", 4) || !std::memcmp(magic, "PIRS", 4) ||
                    !std::memcmp(magic, "CON ", 4));
}

// The SDK's install leaves a licence of 0 when the package lists no licence
// bits, and the game then treats the DLC as not bought.
void FixZeroLicence(const std::string& name) {
  char sub[64];
  std::snprintf(sub, sizeof sub, "0000000000000000/%08X/Headers/%08X", kTitleId, 2u);
  const auto path = DataRoot() / sub / (name + ".header");
  uint32_t licence = 0;
  if (FILE* f = std::fopen(path.c_str(), "rb")) {
    std::fseek(f, kAggregateDataSize, SEEK_SET);
    if (std::fread(&licence, 4, 1, f) != 1) licence = 0;
    std::fclose(f);
  }
  if (licence != 0) return;
  std::error_code ec;
  std::filesystem::remove(path, ec);
  EnsureLicenceHeader(2u, name);
}

}  // namespace

namespace peggle {

void InstallDlcPackages(const std::filesystem::path& game_root) {
  std::error_code ec;
  const auto dlc_dir = game_root / "dlc";
  if (!std::filesystem::is_directory(dlc_dir, ec)) return;
  auto* content = REX_KERNEL_STATE()->content_manager();
  char sub[64];
  std::snprintf(sub, sizeof sub, "0000000000000000/%08X/%08X", kTitleId, 2u);
  for (const auto& entry : std::filesystem::directory_iterator(dlc_dir, ec)) {
    if (!entry.is_regular_file(ec) || !IsStfsPackage(entry.path())) continue;
    const std::string name = entry.path().filename().string();
    const auto installed = DataRoot() / sub / name;
    if (std::filesystem::is_directory(installed, ec) &&
        !std::filesystem::is_empty(installed, ec)) {
      continue;
    }
    std::fprintf(stderr, "[content] installing %s\n", entry.path().c_str());
    const uint32_t result = content->InstallContent(entry.path());
    if (result != 0) {
      // Don't leave a half-extracted folder that looks installed.
      std::filesystem::remove_all(installed, ec);
      std::fprintf(stderr, "[content] install failed: %08X\n", result);
      continue;
    }
    FixZeroLicence(name);
    std::fprintf(stderr, "[content] installed to %s\n", installed.c_str());
  }
}

}  // namespace peggle
