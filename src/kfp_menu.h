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

/** Graphics options the hooks apply (kfp_hooks.cpp), read when the game creates its textures. */
int ShadowMapSize();
int ReflectionSize();
int ShadowDistancePercent();
/** The game's render size in percent of 1280x720 (kfp.render_scale). */
int RenderScalePercent();
/** gpu.frame_limit when kfp.smooth_frames is on, else 0 (the game is not held). */
double FrameLimitForPacing();

/** Installs the pad filter (remapping, the Start + Select combination) and the menu overlay. */
[[nodiscard]] rex::Result<void> InstallMenu();

}  // namespace kfp
