// kfp - ReXGlue Recompiled Project

#include <rex/app/title_app.h>
#include <rex/settings_registry.h>

#include "generated/default/kfp_init.h"
#include "kfp_menu.h"

class KfpApp : public rex::app::TitleApp {
 public:
  KfpApp() : TitleApp("kfp", GetRecompiledModule()) {}

 protected:
  rex::Result<void> OnConfigure(rex::SettingsRegistry& settings) override {
    if (auto r = TitleApp::OnConfigure(settings); !r) {
      return r;
    }
    return kfp::RegisterMenuSettings(settings);
  }

  rex::Result<void> OnTitleLaunch(rex::kernel::TitleRuntime& title) override {
    if (auto r = TitleApp::OnTitleLaunch(title); !r) {
      return r;
    }
    // Start + Select opens the options menu (frame rate, render resolution, button bindings).
    return kfp::InstallMenu();
  }
};

REX_TITLE_APP(KfpApp)
