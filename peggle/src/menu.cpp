// F1 menu, performance overlay and cheats badge.
//
// The menu opens with F1 (rebindable as bind_peggle_menu in the SDK's F4
// settings) or the controller's Select/Back button. Keyboard: Up/Down select,
// Left/Right/Enter change, Esc goes back. Controller: D-pad, A changes, B goes
// back. The mouse can click rows too. While it is open the game sees no
// controller input, so menu navigation doesn't also move the game's cursor.
//
// The controller is read inside the game's own XamInputGetState calls (the
// SDK's input system isn't safe to poll from the UI thread), and the menu
// actions are queued for the UI thread, which owns all menu state. Select is
// never passed to the game.
//
// The overlay mode is saved in <data root>/settings.ini. Cheats are not saved.

#include <dlfcn.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <imgui.h>

#include <rex/hook.h>
#include <rex/ui/imgui_dialog.h>
#include <rex/ui/imgui_drawer.h>
#include <rex/ui/keybinds.h>
#include <rex/ui/window.h>
#include <rex/ui/window_listener.h>

#include "cheats.h"
#include "menu.h"
#include "paths.h"
#include "variant.h"

namespace {

enum class Action { kToggle, kUp, kDown, kLeft, kRight, kBack };

enum OverlayMode : int { kOverlayFull = 0, kOverlayFps = 1, kOverlayOff = 2, kOverlayCount = 3 };
const char* const kOverlayNames[kOverlayCount] = {"Full", "FPS only", "Off"};
const char* const kOverlayKeys[kOverlayCount] = {"full", "fps", "off"};

std::atomic<bool> g_open{false};
std::atomic<uint64_t> g_game_frames{0};  // VdSwap calls
std::mutex g_actions_mutex;
std::vector<Action> g_actions;

void Post(Action a) {
  std::lock_guard lock(g_actions_mutex);
  g_actions.push_back(a);
}

std::vector<Action> TakeActions() {
  std::lock_guard lock(g_actions_mutex);
  std::vector<Action> out;
  out.swap(g_actions);
  return out;
}

std::filesystem::path SettingsPath() { return peggle::DataRoot() / "settings.ini"; }

int LoadOverlayMode() {
  std::ifstream in(SettingsPath());
  std::string line;
  while (std::getline(in, line)) {
    if (line.rfind("perf_overlay=", 0) != 0) continue;
    const std::string v = line.substr(13);
    for (int i = 0; i < kOverlayCount; ++i) {
      if (v == kOverlayKeys[i]) return i;
    }
  }
  return kOverlayFps;
}

void SaveOverlayMode(int mode) {
  std::error_code ec;
  std::filesystem::create_directories(peggle::DataRoot(), ec);
  std::ofstream out(SettingsPath(), std::ios::trunc);
  out << "# RePiGgle settings (written by the F1 menu)\n";
  out << "perf_overlay=" << kOverlayKeys[mode] << "\n";
}

// A menu row: a label, an optional value, and what Left/Right/Enter do.
struct Row {
  std::string label;
  std::string value;  // empty for plain actions
  int kind;           // see RowKind
  int index;          // which cheat, for kCheat
};

enum RowKind { kRowOverlay, kRowCheatsMenu, kRowClose, kRowCheat, kRowResetCheats, kRowBack };

class PeggleMenu final : public rex::ui::ImGuiDialog, public rex::ui::WindowInputListener {
 public:
  PeggleMenu(rex::ui::ImGuiDrawer* drawer, rex::ui::Window* window)
      : rex::ui::ImGuiDialog(drawer), window_(window), overlay_mode_(LoadOverlayMode()) {
    if (window_) window_->AddInputListener(this, SIZE_MAX);
    rex::ui::RegisterBind("bind_peggle_menu", "F1", "Toggle the RePiGgle menu",
                          [] { Post(Action::kToggle); });
  }

  // Keys go to the menu, not the game, while it is open. F1 itself is left
  // to the keybind.
  void OnKeyDown(rex::ui::KeyEvent& e) override {
    if (!g_open.load(std::memory_order_relaxed)) return;
    using VK = rex::ui::VirtualKey;
    switch (e.virtual_key()) {
      case VK::kUp: Post(Action::kUp); break;
      case VK::kDown: Post(Action::kDown); break;
      case VK::kLeft: Post(Action::kLeft); break;
      case VK::kRight:
      case VK::kReturn: Post(Action::kRight); break;
      case VK::kEscape: Post(Action::kBack); break;
      default: return;
    }
    e.set_handled(true);
  }
  void OnKeyUp(rex::ui::KeyEvent& e) override {
    if (!g_open.load(std::memory_order_relaxed)) return;
    using VK = rex::ui::VirtualKey;
    switch (e.virtual_key()) {
      case VK::kUp: case VK::kDown: case VK::kLeft: case VK::kRight:
      case VK::kReturn: case VK::kEscape:
        e.set_handled(true);
        break;
      default:
        break;
    }
  }

 protected:
  void OnDraw(ImGuiIO& io) override {
    for (Action a : TakeActions()) Apply(a);
    UpdateStats();
    const float scale = std::max(1.0f, io.DisplaySize.y / 720.0f);
    if (overlay_mode_ != kOverlayOff) DrawPerformance(io, scale);
    if (peggle::cheats::AnyActive()) DrawCheatsBadge(io, scale);
    if (g_open.load(std::memory_order_relaxed)) DrawMenu(io, scale);
  }

 private:
  std::vector<Row> BuildRows() const {
    std::vector<Row> rows;
    if (!in_cheats_) {
      rows.push_back({"Performance overlay", kOverlayNames[overlay_mode_], kRowOverlay, 0});
      rows.push_back({"Cheats", ">", kRowCheatsMenu, 0});
      rows.push_back({"Close", "", kRowClose, 0});
    } else {
      int count = 0;
      const auto* toggles = peggle::cheats::Toggles(&count);
      for (int i = 0; i < count; ++i) {
        rows.push_back({toggles[i].label, toggles[i].get() ? "On" : "Off", kRowCheat, i});
      }
      rows.push_back({"Turn all cheats off", "", kRowResetCheats, 0});
      rows.push_back({"Back", "", kRowBack, 0});
    }
    return rows;
  }

  void SetOpen(bool open) {
    g_open.store(open, std::memory_order_relaxed);
    if (!open) {
      in_cheats_ = false;
      selected_ = 0;
    }
  }

  void Back() {
    if (in_cheats_) {
      in_cheats_ = false;
      selected_ = 1;  // the Cheats row
    } else {
      SetOpen(false);
    }
  }

  // dir: -1 for Left, +1 for Right/Enter/A/click.
  void Activate(const Row& row, int dir) {
    switch (row.kind) {
      case kRowOverlay:
        overlay_mode_ = (overlay_mode_ + dir + kOverlayCount) % kOverlayCount;
        SaveOverlayMode(overlay_mode_);
        break;
      case kRowCheatsMenu:
        if (dir > 0) {
          in_cheats_ = true;
          selected_ = 0;
        }
        break;
      case kRowClose:
        if (dir > 0) SetOpen(false);
        break;
      case kRowCheat: {
        int count = 0;
        const auto& t = peggle::cheats::Toggles(&count)[row.index];
        t.set(!t.get());
        break;
      }
      case kRowResetCheats:
        if (dir > 0) peggle::cheats::ResetAll();
        break;
      case kRowBack:
        if (dir > 0) Back();
        break;
    }
  }

  void Apply(Action a) {
    if (a == Action::kToggle) {
      SetOpen(!g_open.load(std::memory_order_relaxed));
      return;
    }
    if (!g_open.load(std::memory_order_relaxed)) return;
    const auto rows = BuildRows();
    const int n = static_cast<int>(rows.size());
    selected_ = std::clamp(selected_, 0, n - 1);
    switch (a) {
      case Action::kUp: selected_ = (selected_ + n - 1) % n; break;
      case Action::kDown: selected_ = (selected_ + 1) % n; break;
      case Action::kLeft: Activate(rows[selected_], -1); break;
      case Action::kRight: Activate(rows[selected_], +1); break;
      case Action::kBack: Back(); break;
      default: break;
    }
  }

  void DrawMenu(ImGuiIO& io, float scale) {
    const auto rows = BuildRows();
    selected_ = std::clamp(selected_, 0, static_cast<int>(rows.size()) - 1);
    const float width = 440.0f * scale;
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f),
                            ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(width, 0), ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.94f);
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                   ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNav |
                                   ImGuiWindowFlags_AlwaysAutoResize;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(18 * scale, 14 * scale));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 10 * scale);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8 * scale, 6 * scale));
    if (ImGui::Begin("##peggle_menu", nullptr, flags)) {
      ImGui::SetWindowFontScale(scale * 1.15f);
      ImGui::TextColored(ImVec4(1.0f, 0.62f, 0.15f, 1.0f), "RePiGgle");
      ImGui::SameLine();
      ImGui::TextDisabled("%s", in_cheats_ ? "Cheats" : peggle::variant::kName);
      ImGui::Separator();
      ImGui::SetWindowFontScale(scale);
      const float row_h = ImGui::GetTextLineHeight() + 10 * scale;
      for (int i = 0; i < static_cast<int>(rows.size()); ++i) {
        const Row& row = rows[i];
        ImGui::PushID(i);
        const ImVec2 start = ImGui::GetCursorPos();
        if (ImGui::Selectable("##row", i == selected_, 0, ImVec2(0, row_h))) {
          selected_ = i;
          Activate(row, +1);
        }
        if (ImGui::IsItemHovered() && io.MouseDelta.x != 0.0f) selected_ = i;
        const float text_y = start.y + 5 * scale;
        ImGui::SetCursorPos(ImVec2(start.x + 8 * scale, text_y));
        ImGui::TextUnformatted(row.label.c_str());
        if (!row.value.empty()) {
          const float vw = ImGui::CalcTextSize(row.value.c_str()).x;
          ImGui::SetCursorPos(ImVec2(ImGui::GetWindowContentRegionMax().x - vw - 8 * scale, text_y));
          const bool on = row.value == "On";
          ImGui::TextColored(on ? ImVec4(0.35f, 1.0f, 0.35f, 1.0f) : ImVec4(0.85f, 0.85f, 0.9f, 1.0f),
                             "%s", row.value.c_str());
        }
        ImGui::SetCursorPos(ImVec2(start.x, start.y + row_h + ImGui::GetStyle().ItemSpacing.y));
        ImGui::PopID();
      }
      ImGui::Separator();
      ImGui::SetWindowFontScale(scale * 0.85f);
      ImGui::TextDisabled("Up/Down or D-pad: select   Left/Right, Enter or A: change");
      ImGui::TextDisabled("Esc or B: back   F1 or Select: close");
    }
    ImGui::End();
    ImGui::PopStyleVar(3);
  }

  // Display frame times, sampled here (one ImGui frame per presented frame),
  // and the game's frame rate from its VdSwap calls. Recomputed twice a second.
  void UpdateStats() {
    const auto now = std::chrono::steady_clock::now();
    if (have_last_) {
      frame_ms_.push_back(std::chrono::duration<float, std::milli>(now - last_frame_).count());
    }
    last_frame_ = now;
    have_last_ = true;
    const float window_ms = std::chrono::duration<float, std::milli>(now - window_start_).count();
    if (window_ms < 500.0f) return;
    const uint64_t swaps = g_game_frames.load(std::memory_order_relaxed);
    game_fps_ = static_cast<float>(swaps - last_swaps_) * 1000.0f / window_ms;
    last_swaps_ = swaps;
    if (!frame_ms_.empty()) {
      float sum = 0.0f;
      for (float f : frame_ms_) sum += f;
      avg_ms_ = sum / frame_ms_.size();
      std::sort(frame_ms_.begin(), frame_ms_.end());
      const size_t worst = frame_ms_.size() / 100;  // 1% low
      low_ms_ = frame_ms_[frame_ms_.size() - 1 - worst];
      frame_ms_.clear();
    }
    window_start_ = now;
  }

  void DrawPerformance(ImGuiIO& io, float scale) {
    (void)io;
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs |
                                   ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNav |
                                   ImGuiWindowFlags_AlwaysAutoResize |
                                   ImGuiWindowFlags_NoFocusOnAppearing;
    ImGui::SetNextWindowPos(ImVec2(10 * scale, 10 * scale), ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.55f);
    if (ImGui::Begin("##peggle_perf", nullptr, flags)) {
      ImGui::SetWindowFontScale(scale);
      ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.3f, 1.0f, 0.3f, 1.0f));
      const float fps = avg_ms_ > 0.0f ? 1000.0f / avg_ms_ : 0.0f;
      if (overlay_mode_ == kOverlayFps) {
        ImGui::Text("%.0f FPS", fps);
      } else {
        ImGui::Text("RePiGgle - %s", peggle::variant::kName);
        ImGui::Text("Display: %.1f FPS (%.2f ms)", fps, avg_ms_);
        ImGui::Text("1%% low:  %.2f ms", low_ms_);
        ImGui::Text("Game:    %.1f FPS", game_fps_);
      }
      ImGui::PopStyleColor();
    }
    ImGui::End();
  }

  void DrawCheatsBadge(ImGuiIO& io, float scale) {
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs |
                                   ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNav |
                                   ImGuiWindowFlags_AlwaysAutoResize |
                                   ImGuiWindowFlags_NoFocusOnAppearing;
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x - 10 * scale, 10 * scale), ImGuiCond_Always,
                            ImVec2(1.0f, 0.0f));
    ImGui::SetNextWindowBgAlpha(0.55f);
    if (ImGui::Begin("##peggle_cheats_badge", nullptr, flags)) {
      ImGui::SetWindowFontScale(scale);
      ImGui::TextColored(ImVec4(1.0f, 0.62f, 0.15f, 1.0f), "Cheats on");
    }
    ImGui::End();
  }

  rex::ui::Window* window_;
  int overlay_mode_;
  std::vector<float> frame_ms_;
  std::chrono::steady_clock::time_point last_frame_{};
  std::chrono::steady_clock::time_point window_start_ = std::chrono::steady_clock::now();
  bool have_last_ = false;
  uint64_t last_swaps_ = 0;
  float avg_ms_ = 0.0f, low_ms_ = 0.0f, game_fps_ = 0.0f;
  bool in_cheats_ = false;
  int selected_ = 0;
};

// ---------------------------------------------------------------------------
// Controller
// ---------------------------------------------------------------------------

using ImportFn = void (*)(PPCContext&, uint8_t*);

ImportFn Original(const char* name) {
  auto fn = reinterpret_cast<ImportFn>(dlsym(RTLD_NEXT, name));
  if (!fn) std::fprintf(stderr, "[menu] %s: SDK export not found\n", name);
  return fn;
}

constexpr uint16_t kPadUp = 0x0001, kPadDown = 0x0002, kPadLeft = 0x0004, kPadRight = 0x0008;
constexpr uint16_t kPadBack = 0x0020, kPadA = 0x1000, kPadB = 0x2000;
constexpr uint16_t kVkPadBack = 0x5815;  // XINPUT_KEYSTROKE virtual key for Back
constexpr uint32_t kErrorEmpty = 0x10D2;

bool IsGuest(uint32_t addr) { return addr >= 0x10000u && addr < 0xF0000000u; }

uint16_t LoadBE16(const uint8_t* p) { return static_cast<uint16_t>(p[0] << 8 | p[1]); }
void StoreBE16(uint8_t* p, uint16_t v) {
  p[0] = static_cast<uint8_t>(v >> 8);
  p[1] = static_cast<uint8_t>(v);
}

}  // namespace

namespace peggle {

void CreateMenu(rex::ui::ImGuiDrawer* drawer, rex::ui::Window* window) {
  if (drawer) new PeggleMenu(drawer, window);  // dialogs live for the whole run
  // Debugging: REPIGGLE_MENU_SCRIPT="10,toggle,down,right" waits 10 s, then
  // posts one menu action every 2 s, as if from the keyboard or controller.
  if (const char* script = std::getenv("REPIGGLE_MENU_SCRIPT"); script && *script) {
    std::thread([steps = std::string(script)] {
      size_t pos = 0;
      while (pos <= steps.size()) {
        const size_t comma = std::min(steps.find(',', pos), steps.size());
        const std::string step = steps.substr(pos, comma - pos);
        pos = comma + 1;
        if (!step.empty() && std::isdigit(static_cast<unsigned char>(step[0]))) {
          std::this_thread::sleep_for(std::chrono::seconds(std::atoi(step.c_str())));
          continue;
        }
        static const struct { const char* name; Action action; } kSteps[] = {
            {"toggle", Action::kToggle}, {"up", Action::kUp},       {"down", Action::kDown},
            {"left", Action::kLeft},     {"right", Action::kRight}, {"back", Action::kBack}};
        for (const auto& k : kSteps) {
          if (step == k.name) Post(k.action);
        }
        std::fprintf(stderr, "[menu] script: %s\n", step.c_str());
        std::this_thread::sleep_for(std::chrono::seconds(2));
      }
    }).detach();
  }
}

}  // namespace peggle

// VdSwap: the game presents one frame.
extern "C" REX_FUNC(__imp__VdSwap) {
  static ImportFn orig = Original("__imp__VdSwap");
  g_game_frames.fetch_add(1, std::memory_order_relaxed);
  orig(ctx, base);
}

// XamInputGetState(user, flags, XINPUT_STATE*): packet number (u32), then
// the gamepad: buttons (u16), triggers (2 x u8), sticks (4 x s16).
extern "C" REX_FUNC(__imp__XamInputGetState) {
  static ImportFn orig = Original("__imp__XamInputGetState");
  const uint32_t state = ctx.r5.u32;
  orig(ctx, base);
  if (ctx.r3.u32 != 0 || !IsGuest(state)) return;
  uint8_t* pad = base + state + 4;
  const uint16_t buttons = LoadBE16(pad);

  static uint16_t prev = 0;
  const uint16_t pressed = buttons & static_cast<uint16_t>(~prev);
  prev = buttons;
  if (pressed & kPadBack) Post(Action::kToggle);
  if (g_open.load(std::memory_order_relaxed)) {
    if (pressed & kPadUp) Post(Action::kUp);
    if (pressed & kPadDown) Post(Action::kDown);
    if (pressed & kPadLeft) Post(Action::kLeft);
    if (pressed & (kPadRight | kPadA)) Post(Action::kRight);
    if (pressed & kPadB) Post(Action::kBack);
    std::memset(pad, 0, 12);
  } else {
    StoreBE16(pad, buttons & static_cast<uint16_t>(~kPadBack));
  }
}

// XamInputGetKeystrokeEx(user*, flags, XINPUT_KEYSTROKE*): the event queue
// the game's menus read. Drop Back, and everything while the menu is open.
extern "C" REX_FUNC(__imp__XamInputGetKeystrokeEx) {
  static ImportFn orig = Original("__imp__XamInputGetKeystrokeEx");
  const uint64_t r3 = ctx.r3.u64, r4 = ctx.r4.u64, r5 = ctx.r5.u64;
  const uint32_t keystroke = ctx.r5.u32;
  for (int i = 0; i < 32; ++i) {
    ctx.r3.u64 = r3;
    ctx.r4.u64 = r4;
    ctx.r5.u64 = r5;
    orig(ctx, base);
    if (ctx.r3.u32 != 0 || !IsGuest(keystroke)) return;
    const bool drop = g_open.load(std::memory_order_relaxed) ||
                      LoadBE16(base + keystroke) == kVkPadBack;
    if (!drop) return;
  }
  ctx.r3.u64 = kErrorEmpty;
}
