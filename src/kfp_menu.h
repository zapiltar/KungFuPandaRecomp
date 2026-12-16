// kfp - the options menu: Start + Select (Back) together opens it during play.
//
// Frame rate, render resolution and button bindings. Its settings are ordinary ReXGlue settings
// (gpu.frame_limit, gpu.vsync, gpu.resolution_scale_x/y, kfp.button_map) saved to the config file,
// so they also work from the command line and the config file.

#pragma once

#include <rex/result.h>
#include <rex/settings_registry.h>

namespace kfp {

/** Registers the menu's own settings (kfp.*). Call from the app's OnConfigure. */
[[nodiscard]] rex::Result<void> RegisterMenuSettings(rex::ISettingsRegistry& settings);

/** Installs the pad filter (remapping, the Start + Select combination) and the menu overlay. */
[[nodiscard]] rex::Result<void> InstallMenu();

}  // namespace kfp
