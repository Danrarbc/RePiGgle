// F1 settings menu, telemetry HUD and cheats badge, matching RePiGgle2's.
//
// The menu opens with F1 (rebindable as bind_peggle_menu in the SDK's F4
// settings) or the controller's Select/Back button. Keyboard: Up/Down select,
// Left/Right/Enter adjust, Esc goes back or closes. Controller: D-pad, A
// adjusts, B goes back. Rows and the < > buttons can be clicked. While it is
// open the game sees no controller input.
//
// The settings are the SDK-level ones from RePiGgle2's menu (frame rate,
// VSync, resolution scale, upscaler, HUD, audio sync, EDRAM path, FSR
// sharpness). Its mouse/touch options belong to Peggle 2's input code and its
// Graphics API row to Windows, so they are left out. Settings are saved in
// <data root>/settings.ini; cheats are never saved.
//
// The controller is read inside the game's own XamInputGetState calls (the
// SDK's input system isn't safe to poll from the UI thread), and menu actions
// are queued for the UI thread, which owns all menu state. Select is never
// passed to the game.

#include <dlfcn.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <imgui.h>

#include <rex/cvar.h>
#include <rex/graphics/graphics_system.h>
#include <rex/hook.h>
#include <rex/logging/api.h>
#include <rex/runtime.h>
#include <rex/ui/imgui_dialog.h>
#include <rex/ui/imgui_drawer.h>
#include <rex/ui/keybinds.h>
#include <rex/ui/presenter.h>
#include <rex/ui/window.h>
#include <rex/ui/window_listener.h>

#include "cheats.h"
#include "menu.h"
#include "paths.h"
#include "variant.h"
#if REPIGGLE_NATIVE
#include "native/native_renderer.h"
#endif

#ifndef REPIGGLE_BUILD_SHA
#define REPIGGLE_BUILD_SHA "unknown"
#endif

namespace {

// ---------------------------------------------------------------------------
// Settings
// ---------------------------------------------------------------------------

struct FpsPreset {
  const char* name;
  uint32_t hz;
};
enum { kFps30, kFps60, kFps72, kFps120, kFps144, kFpsUncapped, kFps40, kFpsCount };
const FpsPreset kFpsPresets[kFpsCount] = {
    {"30 Hz", 30},   {"60 Hz", 60},   {"72 Hz", 72},       {"120 Hz", 120},
    {"144 Hz", 144}, {"Uncapped", 0}, {"40 Hz", 40},
};
constexpr int kFpsCycleOrder[] = {kFps40, kFps60, kFps72, kFps120, kFps144, kFpsUncapped};

int StepFps(int cur, int dir) {
  constexpr int n = static_cast<int>(sizeof(kFpsCycleOrder) / sizeof(kFpsCycleOrder[0]));
  int pos = 1;
  for (int i = 0; i < n; ++i) {
    if (kFpsCycleOrder[i] == cur) pos = i;
  }
  return kFpsCycleOrder[(pos + (dir >= 0 ? 1 : -1) + n) % n];
}

enum { kVSyncOff, kVSyncOn, kVSyncCount };
const char* const kVSyncNames[kVSyncCount] = {"Off (Host Pacer)", "On (Swapchain)"};
enum { kLimiterMatch, kLimiterUncapped, kLimiterCount };
const char* const kLimiterNames[kLimiterCount] = {"Match Target Hz", "Uncapped Present"};
enum { kRes180p, kRes360p, kRes540p, kRes720p, kRes1080p, kRes1440p, kRes4K, kResCount };
const char* const kResNames[kResCount] = {"0.25x (180p)", "0.5x (360p)",  "0.75x (540p)",
                                          "1.0x (720p)",  "1.5x (1080p)", "2.0x (1440p)",
                                          "3.0x (4K)"};
const float kResScales[kResCount] = {0.25f, 0.5f, 0.75f, 1.0f, 1.5f, 2.0f, 3.0f};
const uint32_t kResSizes[kResCount][2] = {{320, 180},   {640, 360},   {960, 540},  {1280, 720},
                                          {1920, 1080}, {2560, 1440}, {3840, 2160}};
enum { kTexOriginal, kTexAniso, kTexFsr, kTexOverride, kTexCount };
const char* const kTexNames[kTexCount] = {"Bilinear (720p)", "Bicubic (CAS)", "FSR 1.0",
                                          "Point (Nearest)"};
enum { kHudVisible, kHudMinimal, kHudHidden, kHudCount };
const char* const kHudNames[kHudCount] = {"Visible", "Minimal", "Hidden"};
enum { kAudioNormal, kAudioSafe, kAudioCount };
const char* const kAudioNames[kAudioCount] = {"Normal", "Safe"};
enum { kEdramAuto, kEdramRtv, kEdramRov, kEdramCount };
struct FsrSharpPreset {
  float reduction;
  const char* label;
};
const FsrSharpPreset kFsrSharp[] = {
    {0.00f, "0.00 (Max Sharp)"}, {0.20f, "0.20 (Default)"}, {0.40f, "0.40"}, {0.60f, "0.60"},
    {0.80f, "0.80"},             {1.00f, "1.00 (Mild)"},    {1.25f, "1.25"}, {1.50f, "1.50"},
    {2.00f, "2.00 (Soft)"},
};
constexpr int kFsrSharpCount = static_cast<int>(sizeof(kFsrSharp) / sizeof(kFsrSharp[0]));

enum SettingId {
  kSetFps, kSetVSync, kSetLimiter, kSetRes, kSetTex, kSetHud, kSetAudio, kSetEdram, kSetFsrSharp,
  kSettingCount
};
struct SettingInfo {
  const char* key;
  int default_value;
  int count;
};
const SettingInfo kSettingInfo[kSettingCount] = {
    {"target_fps", kFps60, kFpsCount},       {"vsync", kVSyncOff, kVSyncCount},
    {"limiter", kLimiterMatch, kLimiterCount}, {"res", kRes720p, kResCount},
    {"tex", kTexFsr, kTexCount},             {"hud", kHudVisible, kHudCount},
    {"audio", kAudioSafe, kAudioCount},      {"edram_mode", kEdramAuto, kEdramCount},
    {"fsr_sharp", 1, kFsrSharpCount},
};

// Read by the HUD; written only on the UI thread.
std::atomic<int> g_settings[kSettingCount];

int Setting(int id) { return g_settings[id].load(std::memory_order_relaxed); }

std::filesystem::path SettingsPath() { return peggle::DataRoot() / "settings.ini"; }

void ResetSettingValues() {
  for (int i = 0; i < kSettingCount; ++i) g_settings[i].store(kSettingInfo[i].default_value);
}

void LoadSettings() {
  ResetSettingValues();
  std::ifstream in(SettingsPath());
  std::string line;
  while (std::getline(in, line)) {
    const size_t eq = line.find('=');
    if (line.empty() || line[0] == '#' || eq == std::string::npos) continue;
    const std::string key = line.substr(0, eq);
    const int value = std::atoi(line.c_str() + eq + 1);
    for (int i = 0; i < kSettingCount; ++i) {
      if (key == kSettingInfo[i].key && value >= 0 && value < kSettingInfo[i].count) {
        g_settings[i].store(value);
      }
    }
  }
}

void SaveSettings() {
  std::error_code ec;
  std::filesystem::create_directories(peggle::DataRoot(), ec);
  std::ofstream out(SettingsPath(), std::ios::trunc);
  out << "# RePiGgle F1 Settings Menu (auto-saved)\n";
  for (int i = 0; i < kSettingCount; ++i) out << kSettingInfo[i].key << "=" << Setting(i) << "\n";
}

const char* ActiveGraphicsApiName() {
  if (auto* rt = rex::Runtime::instance()) {
    if (auto* gs = rt->graphics_system()) {
      const std::string name = gs->name();
      if (name == "Vulkan") return "Vulkan";
      if (name == "D3D12") return "D3D12";
    }
  }
  return "Vulkan";
}

// Pushes settings to the SDK. Only what changed since the last call, so the
// EDRAM path (which rebuilds the render backend) isn't reapplied every frame.
void ApplySettings() {
  static int last[kSettingCount] = {-1, -1, -1, -1, -1, -1, -1, -1, -1};
  int cur[kSettingCount];
  for (int i = 0; i < kSettingCount; ++i) cur[i] = Setting(i);
  auto changed = [&](int id) { return cur[id] != last[id]; };

  if (changed(kSetFps) || changed(kSetVSync) || changed(kSetLimiter)) {
    const bool uncapped = cur[kSetFps] == kFpsUncapped || cur[kSetLimiter] == kLimiterUncapped;
    const std::string hz = std::to_string(kFpsPresets[cur[kSetFps]].hz);
    rex::ui::Presenter::SetUncappedPresent(uncapped);
    rex::cvar::SetFlagByName("vsync", cur[kSetVSync] == kVSyncOn ? "true" : "false");
    rex::cvar::SetFlagByName("VSyncInterval", cur[kSetVSync] == kVSyncOn ? "1" : "0");
    rex::cvar::SetFlagByName("TargetFPS", hz);
    rex::cvar::SetFlagByName("target_fps", hz);
    rex::cvar::SetFlagByName("display_refresh_rate", hz);
    // The game's own display/VBlank cadence stays at the console's 60 Hz.
    rex::cvar::SetFlagByName("video_mode_refresh_rate", "60");
  }
  if (changed(kSetRes)) {
    rex::ui::Presenter::SetResolutionScale(kResScales[cur[kSetRes]]);
    rex::ui::Presenter::RefreshGuestOutputPaintConfig();
  }
  if (changed(kSetTex) || changed(kSetFsrSharp)) {
    const int tex = cur[kSetTex];
    const char* effect = tex == kTexAniso ? "cas" : tex == kTexFsr ? "fsr"
                       : tex == kTexOverride ? "point" : "bilinear";
    const char* cas = tex == kTexAniso ? "0.85" : tex == kTexOverride ? "1.0" : "0.0";
    char sharp[32];
    std::snprintf(sharp, sizeof sharp, "%.2f", kFsrSharp[cur[kSetFsrSharp]].reduction);
    rex::cvar::SetFlagByName("texture_upscale_mode", std::to_string(tex));
    rex::cvar::SetFlagByName("present_effect", effect);
    rex::cvar::SetFlagByName("present_cas_additional_sharpness", cas);
    rex::cvar::SetFlagByName("present_fsr_sharpness_reduction", sharp);
    rex::ui::Presenter::RefreshGuestOutputPaintConfig();
  }
  if (changed(kSetAudio)) {
    rex::cvar::SetFlagByName("audio_safe_sync", cur[kSetAudio] == kAudioSafe ? "true" : "false");
  }
  // Auto is the SDK default: leave it alone at startup, apply on any change.
  if (changed(kSetEdram) && (last[kSetEdram] != -1 || cur[kSetEdram] != kEdramAuto)) {
    const int m = cur[kSetEdram];
    rex::cvar::SetFlagByName("render_target_path_d3d12", m == kEdramRtv ? "rtv" : m == kEdramRov ? "rov" : "");
    rex::cvar::SetFlagByName("render_target_path_vulkan", m == kEdramRtv ? "fbo" : m == kEdramRov ? "fsi" : "");
  }
  for (int i = 0; i < kSettingCount; ++i) last[i] = cur[i];
}

// ---------------------------------------------------------------------------
// Telemetry
// ---------------------------------------------------------------------------

std::atomic<uint64_t> g_vdswap_calls{0};  // the game's VdSwap calls (one per frame)

class FrameTimeWindow {
 public:
  void Push(float ms) {
    std::lock_guard lock(mutex_);
    samples_.push_back(ms);
  }
  // p99 and max of the samples since the last call.
  bool Consume(float* p99, float* max) {
    std::vector<float> local;
    {
      std::lock_guard lock(mutex_);
      local.swap(samples_);
    }
    if (local.empty()) return false;
    std::sort(local.begin(), local.end());
    *p99 = local[static_cast<size_t>(0.99 * (local.size() - 1))];
    *max = local.back();
    return true;
  }

 private:
  std::mutex mutex_;
  std::vector<float> samples_;
};
FrameTimeWindow g_host_frame_times;

// Per-second rates, sampled by a background thread as in RePiGgle2.
struct Rates {
  std::atomic<float> host_fps{0}, rendered_fps{0}, sim_fps{0}, host_p99{0}, host_max{0};
  std::atomic<uint32_t> hook{0}, vdswap{0}, gpuswap{0}, vblank{0}, present{0};
  std::atomic<uint32_t> gpu_draws{0}, gpu_resolves{0};
  std::atomic<uint64_t> gpu_early{0}, gpu_timeouts{0};
  std::atomic<int> gpu_lost{0};
};
Rates g_rates;

void SampleRatesForever() {
  uint64_t last_rendered = rex::ui::Presenter::rendered_frame_count();
  uint64_t last_host = rex::ui::Presenter::host_present_count();
  uint64_t last_vdswap = 0, last_vblank = 0, last_gpuswap = 0, last_hook = 0;
  auto next = std::chrono::steady_clock::now() + std::chrono::seconds(1);
  for (;;) {
    std::this_thread::sleep_until(next);
    next += std::chrono::seconds(1);
    const uint64_t rendered = rex::ui::Presenter::rendered_frame_count();
    const uint64_t host = rex::ui::Presenter::host_present_count();
    const rex::RexBootTelemetrySnapshot tel = rex::GetBootTelemetrySnapshot();
    rex::system::CommandProcessorHangState cp{};
    bool has_cp = false;
    if (auto* rt = rex::Runtime::instance()) {
      if (auto* gs = rt->graphics_system()) has_cp = gs->GetCommandProcessorHangState(cp);
    }
    const uint64_t hook = g_vdswap_calls.load(std::memory_order_relaxed);
    const uint64_t gpuswap = has_cp ? cp.refresh_guest_output_count : 0;
    g_rates.rendered_fps.store(static_cast<float>(rendered - last_rendered));
    g_rates.host_fps.store(static_cast<float>(host - last_host));
    g_rates.present.store(static_cast<uint32_t>(host - last_host));
    g_rates.hook.store(static_cast<uint32_t>(hook - last_hook));
    g_rates.sim_fps.store(static_cast<float>(hook - last_hook));
    g_rates.vdswap.store(static_cast<uint32_t>(tel.vd_swaps - last_vdswap));
    g_rates.vblank.store(static_cast<uint32_t>(tel.vblanks - last_vblank));
    g_rates.gpuswap.store(static_cast<uint32_t>(gpuswap - last_gpuswap));
    if (has_cp) {
      g_rates.gpu_draws.store(cp.gpu_draws_per_sec);
      g_rates.gpu_resolves.store(cp.gpu_resolves_per_sec);
      g_rates.gpu_early.store(cp.issue_swap_early_returns);
      g_rates.gpu_timeouts.store(cp.fence_timeout_count);
      g_rates.gpu_lost.store(cp.device_lost ? 1 : 0);
    }
    float p99 = 0, max = 0;
    if (g_host_frame_times.Consume(&p99, &max)) {
      g_rates.host_p99.store(p99);
      g_rates.host_max.store(max);
    }
    last_rendered = rendered;
    last_host = host;
    last_hook = hook;
    last_vdswap = tel.vd_swaps;
    last_vblank = tel.vblanks;
    last_gpuswap = gpuswap;
  }
}

// ---------------------------------------------------------------------------
// Menu actions
// ---------------------------------------------------------------------------

enum class Action { kToggle, kUp, kDown, kLeft, kRight, kBack };

std::atomic<bool> g_open{false};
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

struct ViewportRect {
  float x, y, w, h;
};

ViewportRect Compute16x9Viewport(float client_w, float client_h) {
  constexpr float kAspect = 16.0f / 9.0f;
  ViewportRect vp{0.0f, 0.0f, client_w, client_h};
  if (client_w <= 1.0f || client_h <= 1.0f) return vp;
  if (client_w / client_h > kAspect) {
    vp.w = client_h * kAspect;
    vp.x = 0.5f * (client_w - vp.w);
  } else if (client_w / client_h < kAspect) {
    vp.h = client_w / kAspect;
    vp.y = 0.5f * (client_h - vp.h);
  }
  return vp;
}

const ImVec4 kYellow(1.0f, 1.0f, 0.25f, 1.0f);
const ImVec4 kGold(1.0f, 0.84f, 0.25f, 1.0f);
const ImVec4 kActiveGreen(0.45f, 1.0f, 0.55f, 1.0f);

class PeggleMenu final : public rex::ui::ImGuiDialog, public rex::ui::WindowInputListener {
 public:
  PeggleMenu(rex::ui::ImGuiDrawer* drawer, rex::ui::Window* window)
      : rex::ui::ImGuiDialog(drawer), window_(window) {
    LoadSettings();
    if (window_) window_->AddInputListener(this, SIZE_MAX);
    rex::ui::RegisterBind("bind_peggle_menu", "F1", "Toggle the RePiGgle settings menu",
                          [] { Post(Action::kToggle); });
    std::thread(SampleRatesForever).detach();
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
    const auto now = std::chrono::steady_clock::now();
    if (have_prev_frame_) {
      g_host_frame_times.Push(std::chrono::duration<float, std::milli>(now - prev_frame_).count());
    }
    prev_frame_ = now;
    have_prev_frame_ = true;

    for (Action a : TakeActions()) Apply(a);
    ApplySettings();
    if (Setting(kSetHud) != kHudHidden) DrawTelemetryHud(io);
    const std::string status = peggle::cheats::Status();
    if (peggle::cheats::AnyActive() || !status.empty()) DrawCheatsBadge(io, status);
    if (g_open.load(std::memory_order_relaxed)) DrawSettingsMenu(io);
  }

 private:
  // Main menu rows: the settings, then "Cheats (Beta) >". Cheats submenu
  // rows: the toggles, then Reset All Cheats, then Back.
  int RowCount() const {
    if (!in_cheats_) return kSettingCount + 1;
    int toggles = 0, actions = 0;
    peggle::cheats::Toggles(&toggles);
    peggle::cheats::Actions(&actions);
    return toggles + actions + 2;
  }

  void SetOpen(bool open) {
    g_open.store(open, std::memory_order_relaxed);
    if (!open) in_cheats_ = false;
  }

  void Back() {
    if (in_cheats_) {
      in_cheats_ = false;
    } else {
      SetOpen(false);
    }
  }

  void StepSetting(int id, int dir) {
    const int count = kSettingInfo[id].count;
    int next = id == kSetFps ? StepFps(Setting(id), dir) : (Setting(id) + dir + count) % count;
    g_settings[id].store(next);
    SaveSettings();
  }

  void StepMainRow(int row, int dir) {
    if (row < kSettingCount) {
      StepSetting(row, dir);
    } else if (dir > 0) {
      in_cheats_ = true;
      selected_cheat_ = 0;
    }
  }

  void StepCheatRow(int row, int dir) {
    int toggles = 0;
    const auto* t = peggle::cheats::Toggles(&toggles);
    int actions = 0;
    const auto* act = peggle::cheats::Actions(&actions);
    if (row < toggles) {
      t[row].set(!t[row].get());
    } else if (row < toggles + actions) {
      if (dir > 0) act[row - toggles].run();
    } else if (row == toggles + actions) {
      if (dir > 0) peggle::cheats::ResetAll();
    } else if (dir > 0) {
      in_cheats_ = false;
    }
  }

  void Apply(Action a) {
    if (a == Action::kToggle) {
      SetOpen(!g_open.load(std::memory_order_relaxed));
      return;
    }
    if (!g_open.load(std::memory_order_relaxed)) return;
    const int n = RowCount();
    int& sel = in_cheats_ ? selected_cheat_ : selected_main_;
    sel = std::clamp(sel, 0, n - 1);
    switch (a) {
      case Action::kUp: sel = (sel + n - 1) % n; break;
      case Action::kDown: sel = (sel + 1) % n; break;
      case Action::kLeft:
      case Action::kRight: {
        const int dir = a == Action::kLeft ? -1 : 1;
        if (in_cheats_) StepCheatRow(sel, dir);
        else StepMainRow(sel, dir);
        break;
      }
      case Action::kBack: Back(); break;
      default: break;
    }
  }

  // ">> Label:   <  value  >" row, as in RePiGgle2.
  void DrawOption(int index, int selected, const char* label, const char* value, bool active_tint,
                  int* clicked_row, int* clicked_dir) {
    const bool is_selected = selected == index;
    if (is_selected) ImGui::PushStyleColor(ImGuiCol_Text, kYellow);
    else if (active_tint) ImGui::PushStyleColor(ImGuiCol_Text, kActiveGreen);
    char row_id[96];
    std::snprintf(row_id, sizeof row_id, "%s %-20s##row%d", is_selected ? ">>" : "  ", label, index);
    if (ImGui::Selectable(row_id, is_selected, ImGuiSelectableFlags_AllowOverlap,
                          ImVec2(kLabelColW, 0))) {
      *clicked_row = index;
      *clicked_dir = 1;
    }
    ImGui::SameLine();
    char btn_l[16], btn_r[16];
    std::snprintf(btn_l, sizeof btn_l, "<##opt%d", index);
    std::snprintf(btn_r, sizeof btn_r, ">##opt%d", index);
    if (ImGui::Button(btn_l, ImVec2(kStepBtnW, 0))) {
      *clicked_row = index;
      *clicked_dir = -1;
    }
    ImGui::SameLine();
    const float value_x = ImGui::GetCursorPosX();
    ImGui::Text(" %-22s ", value);
    ImGui::SameLine(value_x + kValColW);
    if (ImGui::Button(btn_r, ImVec2(kStepBtnW, 0))) {
      *clicked_row = index;
      *clicked_dir = 1;
    }
    if (is_selected || active_tint) ImGui::PopStyleColor();
  }

  void DrawAction(int index, int selected, const char* label, const char* btn_label,
                  const ImVec4& accent, int* clicked_row) {
    const bool is_selected = selected == index;
    ImGui::PushStyleColor(ImGuiCol_Text, is_selected ? kYellow : accent);
    char row_id[96];
    std::snprintf(row_id, sizeof row_id, "%s %-28s##act%d", is_selected ? ">>" : "  ", label, index);
    if (ImGui::Selectable(row_id, is_selected, ImGuiSelectableFlags_AllowOverlap,
                          ImVec2(kLabelColW + kStepBtnW + 16.0f, 0))) {
      *clicked_row = index;
    }
    ImGui::PopStyleColor();
    ImGui::SameLine();
    char btn_id[64];
    std::snprintf(btn_id, sizeof btn_id, "%s##btn%d", btn_label, index);
    if (ImGui::Button(btn_id, ImVec2(kValColW, 0))) *clicked_row = index;
  }

  void DrawSettingsMenu(ImGuiIO& io) {
    const ViewportRect vp = Compute16x9Viewport(io.DisplaySize.x, io.DisplaySize.y);
    ImGui::SetNextWindowSize(ImVec2(620, 520), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowPos(ImVec2(vp.x + vp.w * 0.5f, vp.y + vp.h * 0.5f), ImGuiCond_Always,
                            ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowBgAlpha(0.92f);
    bool open = true;
    int clicked_row = -1, clicked_dir = 0;
    if (ImGui::Begin("ReXGlue Settings (F1)", &open,
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_AlwaysAutoResize)) {
      if (in_cheats_) DrawCheatsPage(&clicked_row, &clicked_dir, &open);
      else DrawMainPage(&clicked_row, &clicked_dir, &open);
    }
    ImGui::End();
    if (clicked_row >= 0) {
      if (in_cheats_) {
        selected_cheat_ = clicked_row;
        StepCheatRow(clicked_row, clicked_dir);
      } else {
        selected_main_ = clicked_row;
        StepMainRow(clicked_row, clicked_dir);
      }
    }
    if (!open) SetOpen(false);
  }

  void DrawMainPage(int* clicked_row, int* clicked_dir, bool* open) {
    const int sel = selected_main_;
    ImGui::TextColored(ImVec4(0.4f, 0.85f, 1.0f, 1.0f), "Performance & Simulation Cadence");
    ImGui::Separator();
    ImGui::Spacing();
    DrawOption(kSetFps, sel, "Target FPS / Hz:", kFpsPresets[Setting(kSetFps)].name, false,
               clicked_row, clicked_dir);
    DrawOption(kSetVSync, sel, "VSync:", kVSyncNames[Setting(kSetVSync)], false, clicked_row,
               clicked_dir);
    DrawOption(kSetLimiter, sel, "FPS Limiter Mode:", kLimiterNames[Setting(kSetLimiter)], false,
               clicked_row, clicked_dir);
    DrawOption(kSetRes, sel, "Resolution Scale:", kResNames[Setting(kSetRes)], false, clicked_row,
               clicked_dir);
    DrawOption(kSetTex, sel, "Upscaler / Filter:", kTexNames[Setting(kSetTex)], false, clicked_row,
               clicked_dir);
    DrawOption(kSetHud, sel, "Telemetry HUD:", kHudNames[Setting(kSetHud)], false, clicked_row,
               clicked_dir);
    DrawOption(kSetAudio, sel, "Audio Buffer Sync:", kAudioNames[Setting(kSetAudio)], false,
               clicked_row, clicked_dir);
    char edram_auto[48];
    std::snprintf(edram_auto, sizeof edram_auto, "Auto (RTV on iGPU [%s])",
                  rex::ui::Presenter::GetActiveEdramPathName());
    const char* edram_names[kEdramCount] = {edram_auto, "RTV / FBO", "ROV / FSI"};
    DrawOption(kSetEdram, sel, "EDRAM Mode:", edram_names[Setting(kSetEdram)], false, clicked_row,
               clicked_dir);
    DrawOption(kSetFsrSharp, sel, "FSR Sharpness:", kFsrSharp[Setting(kSetFsrSharp)].label, false,
               clicked_row, clicked_dir);

    // Submenu link: Cheats (Beta) >
    {
      const bool is_selected = sel == kSettingCount;
      ImGui::PushStyleColor(ImGuiCol_Text, is_selected ? kYellow
                                           : peggle::cheats::AnyActive() ? kActiveGreen : kGold);
      char row_id[64];
      std::snprintf(row_id, sizeof row_id, "%s %-20s##row%d", is_selected ? ">>" : "  ",
                    "Cheats (Beta) >", kSettingCount);
      if (ImGui::Selectable(row_id, is_selected, ImGuiSelectableFlags_AllowOverlap,
                            ImVec2(kLabelColW, 0))) {
        *clicked_row = kSettingCount;
        *clicked_dir = 1;
      }
      ImGui::SameLine();
      if (ImGui::Button("Open >##cheats_open", ImVec2(kValColW + kStepBtnW * 2.0f + 16.0f, 0))) {
        *clicked_row = kSettingCount;
        *clicked_dir = 1;
      }
      ImGui::PopStyleColor();
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();
    if (ImGui::Button("Reset Defaults")) {
      ResetSettingValues();
      SaveSettings();
    }
    ImGui::SameLine();
    if (ImGui::Button("Close (F1)")) *open = false;
    ImGui::SameLine();
    ImGui::TextColored(ImVec4(0.65f, 0.90f, 0.65f, 1.0f), "(Auto-saved to settings.ini)");
    ImGui::TextColored(ImVec4(0.75f, 0.75f, 0.75f, 1.0f),
                       "Nav: [Up/Down] Select  |  [Left/Right/Enter] Adjust  |  [F1/Esc] Close");
  }

  void DrawCheatsPage(int* clicked_row, int* clicked_dir, bool* open) {
    const int sel = selected_cheat_;
    ImGui::TextColored(kGold, "Cheats (Beta)");
    ImGui::SameLine();
    ImGui::TextColored(ImVec4(0.70f, 0.78f, 0.85f, 1.0f), "- Reset OFF automatically on boot");
    ImGui::Separator();
    ImGui::Spacing();
    int toggles = 0;
    const auto* t = peggle::cheats::Toggles(&toggles);
    for (int i = 0; i < toggles; ++i) {
      const bool on = t[i].get();
      char label[64];
      std::snprintf(label, sizeof label, "%s:", t[i].label);
      DrawOption(i, sel, label, on ? "ON" : "OFF", on, clicked_row, clicked_dir);
    }
    int action_row = -1;
    int actions = 0;
    const auto* act = peggle::cheats::Actions(&actions);
    for (int i = 0; i < actions; ++i) {
      DrawAction(toggles + i, sel, act[i].label, act[i].button, kGold, &action_row);
    }
    ImGui::Spacing();
    const int reset_row = toggles + actions;
    DrawAction(reset_row, sel, "Reset All Cheats", "Reset", ImVec4(0.95f, 0.55f, 0.55f, 1.0f),
               &action_row);
    DrawAction(reset_row + 1, sel, "< Back to Settings", "Back [Esc / B]",
               ImVec4(0.70f, 0.85f, 1.0f, 1.0f), &action_row);
    if (action_row >= 0) {
      *clicked_row = action_row;
      *clicked_dir = 1;
    }
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();
    if (ImGui::Button("Close (F1)")) *open = false;
    ImGui::SameLine();
    ImGui::TextColored(ImVec4(0.65f, 0.90f, 0.65f, 1.0f), "(Session-only, never saved)");
    ImGui::TextColored(ImVec4(0.75f, 0.75f, 0.75f, 1.0f),
                       "Nav: [Up/Down] Select  |  [Left/Right/Enter] Toggle/Trigger  |  [Esc] Back");
  }

  void DrawTelemetryHud(ImGuiIO& io) {
    (void)io;
    const int hud = Setting(kSetHud);
    ImGui::SetNextWindowPos(ImVec2(14, 14), ImGuiCond_Always);
    ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                             ImGuiWindowFlags_NoSavedSettings |
                             ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav;
    if (!g_open.load(std::memory_order_relaxed)) flags |= ImGuiWindowFlags_NoInputs;
    ImGui::SetNextWindowBgAlpha(0.70f);
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.2f, 1.0f, 0.2f, 1.0f));
    if (ImGui::Begin("##TelemetryHUD", nullptr, flags)) {
      const rex::RexBootTelemetrySnapshot tel = rex::GetBootTelemetrySnapshot();
      const int fps_idx = Setting(kSetFps);
      const bool uncapped = fps_idx == kFpsUncapped || Setting(kSetLimiter) == kLimiterUncapped;
      const float host_fps = g_rates.host_fps.load();
      const float ren_fps = g_rates.rendered_fps.load();
      const float sim_fps = g_rates.sim_fps.load();
      const float speed = sim_fps > 0.0f ? sim_fps / 60.0f : 1.0f;
      const float host_ms = host_fps > 0.0f ? 1000.0f / host_fps : 0.0f;
      const float ren_ms = ren_fps > 0.0f ? 1000.0f / ren_fps : 0.0f;
      const int res = Setting(kSetRes);
      const auto gfb = rex::ui::Presenter::GetGuestFrameBreakdown();
      auto perf_line = [&](bool minimal) {
        ImGui::Text(minimal ? "Perf: CPU=%.2f GPU=%.2f Draws=%u API=%s EDRAM=%s"
                            : "Perf:     CPU=%.2f GPU=%.2f Draws=%u API=%s EDRAM=%s",
                    gfb.active_work_ms, gfb.gpu_hw_ms, gfb.draw_calls_per_frame,
                    ActiveGraphicsApiName(), rex::ui::Presenter::GetActiveEdramPathName());
      };
      auto rate_lines = [&] {
        ImGui::Text("Rates: Hook=%u VdSwap=%u GpuSwap=%u VBlank=%u Present=%u Build=%s",
                    g_rates.hook.load(), g_rates.vdswap.load(), g_rates.gpuswap.load(),
                    g_rates.vblank.load(), g_rates.present.load(), REPIGGLE_BUILD_SHA);
        ImGui::Text("Gpu:   Draws=%u Res=%u Early=%llu Tmo=%llu Lost=%d", g_rates.gpu_draws.load(),
                    g_rates.gpu_resolves.load(),
                    static_cast<unsigned long long>(g_rates.gpu_early.load()),
                    static_cast<unsigned long long>(g_rates.gpu_timeouts.load()),
                    g_rates.gpu_lost.load());
      };
      const char* stage = rex::GetBootStageName(tel.boot_stage);
      const char* cpu_state = rex::GetGuestThreadStateName(tel.guest_state);

      if (hud == kHudVisible) {
        ImGui::Text("[ReXGlue Telemetry | RT=%s]", rex::GetRuntimeBuildTag());
        ImGui::Text("BootStage: %d:%s (0:Init|1:ArenaOK|2:XexOK|3:VFS(%u files)|4:ThreadRun|5:VdSwap) Base=0x%llX%s%s",
                    tel.boot_stage, stage, tel.bundle_assets,
                    static_cast<unsigned long long>(tel.guest_base),
                    tel.boot_error[0] ? " Err=" : "", tel.boot_error[0] ? tel.boot_error : "");
        ImGui::Text("GuestCPU:  Ticks=%llu | PC=0x%08X | LR=0x%08X | State=%s%s | VBlanks=%llu",
                    static_cast<unsigned long long>(tel.guest_ticks), tel.guest_pc, tel.guest_lr,
                    cpu_state, tel.gpu_fence_wait ? "+GPUWait" : "",
                    static_cast<unsigned long long>(tel.vblanks));
        ImGui::Text("GuestGPU:  PM4Packets=%llu | Draws=%llu | Shaders=%llu | VdSwaps=%llu",
                    static_cast<unsigned long long>(tel.pm4_packets),
                    static_cast<unsigned long long>(tel.guest_draws),
                    static_cast<unsigned long long>(tel.shaders_compiled),
                    static_cast<unsigned long long>(tel.vd_swaps));
        perf_line(false);
        ImGui::Text("VFS:       OK=%u | Fail=%u | Last=%s", tel.vfs_opens_ok, tel.vfs_opens_fail,
                    tel.last_fail[0] ? tel.last_fail : "None");
        ImGui::Text("Game:      %s", peggle::variant::kName);
        ImGui::Text("Framerate Mode: %s", kFpsPresets[fps_idx].name);
        ImGui::Text("Host Present:   %.1f FPS (%.2f ms | p99=%.2f max=%.2f)", host_fps, host_ms,
                    g_rates.host_p99.load(), g_rates.host_max.load());
        ImGui::Text("Rendered FPS:   %.1f (%.2f ms)", ren_fps, ren_ms);
        const bool stalled = sim_fps <= 0.1f;
        const bool ok = !stalled && sim_fps >= 57.0f && sim_fps <= 63.0f;
        ImGui::PushStyleColor(ImGuiCol_Text, stalled ? ImVec4(1.0f, 0.25f, 0.25f, 1.0f)
                                             : ok ? ImVec4(0.2f, 1.0f, 0.2f, 1.0f)
                                                  : ImVec4(1.0f, 0.9f, 0.2f, 1.0f));
        ImGui::Text("Guest Logic:    %.1f FPS (%.2fx speed)", sim_fps, speed);
        ImGui::PopStyleColor();
        rate_lines();
        ImGui::Text("Render Res:     %ux%u (%.2fx)", kResSizes[res][0], kResSizes[res][1],
                    kResScales[res]);
        ImGui::Text("VSync:          %s", Setting(kSetVSync) == kVSyncOff ? "Off (Host Pacer)"
                                                                          : "On (Swapchain)");
        ImGui::Text("FPS Limiter:    %s", uncapped ? "Uncapped Present" : "Match Target Hz");
        const int tex = Setting(kSetTex);
        if (tex == kTexFsr) {
          ImGui::Text("Display:        API=%s | Scale=%.2fx | Filter=%s (Sharp=%.2f)",
                      ActiveGraphicsApiName(), kResScales[res], kTexNames[tex],
                      kFsrSharp[Setting(kSetFsrSharp)].reduction);
        } else {
          ImGui::Text("Display:        API=%s | Scale=%.2fx | Filter=%s", ActiveGraphicsApiName(),
                      kResScales[res], kTexNames[tex]);
        }
        ImGui::Text("Audio:          XMA=%u/320 Frames=%u",
                    rex::ui::Presenter::active_audio_voice_count(),
                    rex::ui::Presenter::submitted_audio_frame_count());
        ImGui::Text("Cheats:         %s", peggle::cheats::AnyActive() ? "ON" : "Off");
        ImGui::Separator();
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.85f, 0.85f, 0.85f, 1.0f));
        ImGui::Text("[F1 / Select] Settings");
        ImGui::PopStyleColor();
      } else if (hud == kHudMinimal) {
        ImGui::Text("BootStage: %d:%s (VFS=%u) RT=%s | GuestCPU: Ticks=%llu PC=0x%08X LR=0x%08X %s%s VBlanks=%llu",
                    tel.boot_stage, stage, tel.bundle_assets, rex::GetRuntimeBuildTag(),
                    static_cast<unsigned long long>(tel.guest_ticks), tel.guest_pc, tel.guest_lr,
                    cpu_state, tel.gpu_fence_wait ? "+GPUWait" : "",
                    static_cast<unsigned long long>(tel.vblanks));
        ImGui::Text("GuestGPU: PM4=%llu Draws=%llu Shaders=%llu VdSwaps=%llu | VFS: OK=%u Fail=%u Last=%s",
                    static_cast<unsigned long long>(tel.pm4_packets),
                    static_cast<unsigned long long>(tel.guest_draws),
                    static_cast<unsigned long long>(tel.shaders_compiled),
                    static_cast<unsigned long long>(tel.vd_swaps), tel.vfs_opens_ok,
                    tel.vfs_opens_fail, tel.last_fail[0] ? tel.last_fail : "None");
        ImGui::Text("Host: %.1f FPS (%.1fms) | Ren: %.1f | Sim: %.1f (%.2fx) | %ux%u | %s | [F1]",
                    host_fps, host_ms, ren_fps, sim_fps, speed, kResSizes[res][0],
                    kResSizes[res][1], peggle::variant::kName);
        perf_line(true);
        rate_lines();
      }
    }
    ImGui::End();
    ImGui::PopStyleColor();
  }

  void DrawCheatsBadge(ImGuiIO& io, const std::string& status) {
    const ViewportRect vp = Compute16x9Viewport(io.DisplaySize.x, io.DisplaySize.y);
    ImGui::SetNextWindowPos(ImVec2(vp.x + vp.w - 14.0f, std::max(14.0f, vp.y + 14.0f)),
                            ImGuiCond_Always, ImVec2(1.0f, 0.0f));
    ImGui::SetNextWindowBgAlpha(0.72f);
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration |
                                   ImGuiWindowFlags_AlwaysAutoResize |
                                   ImGuiWindowFlags_NoSavedSettings |
                                   ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav |
                                   ImGuiWindowFlags_NoInputs;
    if (ImGui::Begin("##CheatsHudBadge", nullptr, flags)) {
      ImGui::TextColored(kGold, "[CHEATS]");
      if (!status.empty()) ImGui::TextColored(ImVec4(1.0f, 1.0f, 1.0f, 1.0f), "%s", status.c_str());
    }
    ImGui::End();
  }

  static constexpr float kLabelColW = 215.0f;
  static constexpr float kStepBtnW = 24.0f;
  static constexpr float kValColW = 205.0f;

  rex::ui::Window* window_;
  bool in_cheats_ = false;
  int selected_main_ = 0;
  int selected_cheat_ = 0;
  std::chrono::steady_clock::time_point prev_frame_{};
  bool have_prev_frame_ = false;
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

// Debugging: controller presses sent by REPIGGLE_MENU_SCRIPT ("pad:a"), held
// for a few polls of XamInputGetState and queued as keystroke events.
struct PadButton {
  const char* name;
  uint16_t bit;
  uint16_t vk;
};
constexpr PadButton kPadButtons[] = {
    {"a", 0x1000, 0x5800},     {"b", 0x2000, 0x5801},    {"x", 0x4000, 0x5802},
    {"y", 0x8000, 0x5803},     {"up", 0x0001, 0x5810},   {"down", 0x0002, 0x5811},
    {"left", 0x0004, 0x5812},  {"right", 0x0008, 0x5813}, {"start", 0x0010, 0x5814},
    {"back", 0x0020, 0x5815},
};
std::atomic<uint16_t> g_inject_buttons{0};
std::atomic<int> g_inject_polls{0};
std::mutex g_inject_mutex;
std::vector<std::pair<uint16_t, uint16_t>> g_inject_keys;  // (vk, flags)

void InjectPad(const PadButton& b) {
  {
    std::lock_guard lock(g_inject_mutex);
    g_inject_keys.push_back({b.vk, 0x0001});  // XINPUT_KEYSTROKE_KEYDOWN
    g_inject_keys.push_back({b.vk, 0x0002});  // XINPUT_KEYSTROKE_KEYUP
  }
  g_inject_buttons.store(b.bit);
  g_inject_polls.store(6);
}

bool TakeInjectedKey(uint16_t* vk, uint16_t* flags) {
  std::lock_guard lock(g_inject_mutex);
  if (g_inject_keys.empty()) return false;
  *vk = g_inject_keys.front().first;
  *flags = g_inject_keys.front().second;
  g_inject_keys.erase(g_inject_keys.begin());
  return true;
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
          std::this_thread::sleep_for(
              std::chrono::milliseconds(static_cast<int>(std::atof(step.c_str()) * 1000)));
          continue;
        }
        if (step.rfind("pad:", 0) == 0) {
          for (const auto& b : kPadButtons) {
            if (step.compare(4, std::string::npos, b.name) == 0) InjectPad(b);
          }
          std::fprintf(stderr, "[menu] script: %s\n", step.c_str());
          std::this_thread::sleep_for(std::chrono::seconds(1));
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
  g_vdswap_calls.fetch_add(1, std::memory_order_relaxed);
#if REPIGGLE_NATIVE
  const uint32_t packet = ctx.r3.u32;
  orig(ctx, base);
  repiggle::native::AfterVdSwap(base, packet);
#else
  orig(ctx, base);
#endif
}

// XamInputGetState(user, flags, XINPUT_STATE*): packet number (u32), then
// the gamepad: buttons (u16), triggers (2 x u8), sticks (4 x s16).
extern "C" REX_FUNC(__imp__XamInputGetState) {
  static ImportFn orig = Original("__imp__XamInputGetState");
  const uint32_t state = ctx.r5.u32;
  peggle::cheats::OnGuestFrame(ctx, base);
  orig(ctx, base);
  if (ctx.r3.u32 != 0 || !IsGuest(state)) return;
  uint8_t* pad = base + state + 4;
  uint16_t buttons = LoadBE16(pad);
  if (g_inject_polls.load(std::memory_order_relaxed) > 0) {
    g_inject_polls.fetch_sub(1, std::memory_order_relaxed);
    buttons |= g_inject_buttons.load(std::memory_order_relaxed);
    StoreBE16(pad, buttons);
  }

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
  uint16_t inject_vk = 0, inject_flags = 0;
  if (IsGuest(keystroke) && !g_open.load(std::memory_order_relaxed) &&
      TakeInjectedKey(&inject_vk, &inject_flags)) {
    uint8_t* k = base + keystroke;
    std::memset(k, 0, 8);
    StoreBE16(k, inject_vk);
    StoreBE16(k + 4, inject_flags);
    ctx.r3.u64 = 0;
    return;
  }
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
