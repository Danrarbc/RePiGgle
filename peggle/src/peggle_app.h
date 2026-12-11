// peggle - ReXGlue Recompiled Project
//
// Customize your app by overriding virtual hooks from rex::ReXApp.

#pragma once

#include <rex/cvar.h>
#include <rex/rex_app.h>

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
    // The SDK loads no GPU emulation unless asked; use its Xenos plugin.
    config.gpu_plugin = "xenos";
    // license_mask 0 (the SDK default) runs XBLA titles as the trial, which
    // also hides the Peggle Nights DLC. Default to the full game.
    if (REXCVAR_GET(license_mask) == 0u) {
      rex::cvar::SetFlagByName("license_mask", "1");
    }
  }
  // void OnLoadXexImage(std::string& xex_image) override {}
  // void OnPostLoadXexImage() override {}
  // void OnPostSetup() override {}
  // void OnCreateDialogs(rex::ui::ImGuiDrawer* drawer) override {}
  // std::unique_ptr<rex::ui::ImGuiDialog> CreateAchievementsOverlay() override;
  // std::unique_ptr<rex::ui::AchievementNotificationDialog>
  // CreateAchievementNotificationDialog() override;
  // void OnShutdown() override {}
  // void OnConfigurePaths(rex::PathConfig& paths) override {}
};
