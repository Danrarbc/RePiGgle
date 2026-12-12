// peggle - ReXGlue Recompiled Project
//
// Customize your app by overriding virtual hooks from rex::ReXApp.

#pragma once

#include <cstdio>
#include <cstdlib>
#include <filesystem>

#include <rex/cvar.h>
#include <rex/rex_app.h>

#include "menu.h"
#include "variant.h"

namespace peggle {
// content.cpp: extracts STFS packages from <game folder>/dlc/.
void InstallDlcPackages(const std::filesystem::path& game_root);
}  // namespace peggle

REXCVAR_DECLARE(uint32_t, license_mask);

class PeggleApp : public rex::ReXApp {
 public:
  using rex::ReXApp::ReXApp;

  static std::unique_ptr<rex::ui::WindowedApp> Create(
      rex::ui::WindowedAppContext& ctx) {
    // The app name sets the data folder: saves, achievements and shader
    // cache live in <XDG data>/repiggle.
    return std::unique_ptr<PeggleApp>(new PeggleApp(ctx, "repiggle",
        PPCImageConfig));
  }

  // Override virtual hooks for customization:
  // void OnPostInitLogging() override {}
  void OnPreSetup(rex::RuntimeConfig& config) override {
    CheckGameVersion();
    // The SDK loads no GPU emulation unless asked; use its Xenos plugin.
    config.gpu_plugin = "xenos";
    // license_mask 0 (the SDK default) runs XBLA titles as the trial, which
    // also hides the Peggle Nights DLC. Default to the full game.
    if (REXCVAR_GET(license_mask) == 0u) {
      rex::cvar::SetFlagByName("license_mask", "1");
    }
  }
  // The SDK applies default.xexp (a title update) whenever it sits next to
  // default.xex. The recompiled code matches one version only, so stop with a
  // clear message instead of running code against the wrong executable.
  void CheckGameVersion() {
    std::error_code ec;
    const bool has_update = std::filesystem::exists(game_data_root() / "default.xexp", ec);
    if (has_update == peggle::variant::kNeedsTitleUpdate) return;
    std::fprintf(stderr,
                 "This RePiGgle build is for %s, but %s has %s default.xexp.\n"
                 "%s\n",
                 peggle::variant::kName, game_data_root().string().c_str(),
                 has_update ? "a title update," : "no",
                 has_update ? "Use the tu3 build, or remove default.xexp for this one."
                            : "Add Title Update 3 (default.xexp and nightstu.pak), or use "
                              "the base build. See docs/SETUP.md.");
    std::exit(1);
  }

  // void OnLoadXexImage(std::string& xex_image) override {}
  // void OnPostLoadXexImage() override {}
  void OnPostSetup() override { peggle::InstallDlcPackages(game_data_root()); }
  void OnCreateDialogs(rex::ui::ImGuiDrawer* drawer) override {
    peggle::CreateMenu(drawer, window());
  }
  // std::unique_ptr<rex::ui::ImGuiDialog> CreateAchievementsOverlay() override;
  // std::unique_ptr<rex::ui::AchievementNotificationDialog>
  // CreateAchievementNotificationDialog() override;
  // void OnShutdown() override {}
  // void OnConfigurePaths(rex::PathConfig& paths) override {}
};
