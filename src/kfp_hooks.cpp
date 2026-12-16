// kfp - ReXGlue Recompiled Project
//
// Host hooks for Kung Fu Panda. Mid-function hooks (REX_MIDASM_HOOK / REX_MIDASM_AT, from
// <rex/ppc/midasm.h>) placed here are picked up by `rexglue codegen` (hook_sources = ["src"]).

#include "generated/default/kfp_funcs.h"

#include <chrono>
#include <thread>

#include <rex/ppc/midasm.h>

#include "kfp_menu.h"

// Every render texture the game makes goes through one function (r3 usage, r4 format, r5 width,
// r6 height). Two of them are graphics options: the 1024 x 1024 shadow map (a depth format) and
// the 384 x 384 water reflection targets. Their passes size themselves from the textures.
REX_MIDASM_HOOK(KfpTextureSize, (PPCRegister& usage, PPCRegister& format, PPCRegister& width,
                                 PPCRegister& height)) {
  const u32 w = width.u32, h = height.u32;
  if (w == 1024 && h == 1024 && format.u32 == 0x2DA00196 && usage.u32 == 128) {
    width.u64 = height.u64 = static_cast<u32>(kfp::ShadowMapSize());
  } else if (w == 384 && h == 384) {
    width.u64 = height.u64 = static_cast<u32>(kfp::ReflectionSize());
  }
}
REX_MIDASM_AT(KfpTextureSize, 0x8288AD88, before, r3, r4, r5, r6);

// Frame pacing. The game draws as fast as it can and the frame limit only throttled presents, so
// at 30 fps over a third of its frames were dropped or shown twice: the camera judders. Holding
// the game's present function (it calls VdSwap) to the limit's slots shows every frame it makes,
// evenly; the present thread then follows the frames (gpu.title_paces_frames, set in
// InstallMenu). A frame that runs late moves the slots instead of making the next one rush.
REX_MIDASM_HOOK(KfpFramePace, ()) {
  using clock = std::chrono::steady_clock;
  static clock::time_point next = clock::now();
  const double limit = kfp::FrameLimitForPacing();
  const clock::time_point now = clock::now();
  if (limit <= 0.0) {
    next = now;
    return;
  }
  const auto period =
      std::chrono::duration_cast<clock::duration>(std::chrono::duration<double>(1.0 / limit));
  next += period;
  if (next < now) {
    next = now;
  } else {
    std::this_thread::sleep_until(next);
  }
}
REX_MIDASM_AT(KfpFramePace, 0x82205F10, before);

// The shadow setup (f1 = how far shadows reach, 60 by default, or the level's own value). The
// shadow map covers that range, so a shorter one draws fewer objects into it and sharpens the
// shadows that remain.
REX_MIDASM_HOOK(KfpShadowDistance, (PPCRegister& distance)) {
  distance.f64 *= kfp::ShadowDistancePercent() / 100.0;
}
REX_MIDASM_AT(KfpShadowDistance, 0x828582A0, before, f1);

// Direct3D waits for space in the GPU ring buffer in a tight loop (a few db16cyc delays, then a
// check of the GPU's read pointer). That loop only runs while the GPU is behind, and on the
// console it cost an otherwise idle hardware thread nothing; here it keeps a big core at full
// clock and heats the device. A short sleep per pass gives the core back without adding delay
// that matters next to a frame.
REX_MIDASM_HOOK(KfpRingSpaceWait, ()) {
  std::this_thread::sleep_for(std::chrono::microseconds(50));
}
REX_MIDASM_AT(KfpRingSpaceWait, 0x82203780, before);

// The game's yield helper (NtYieldExecution, then "was another thread run?"). Its scheduler
// calls it in a loop while waiting for work; with free cores the yield returns at once, so the
// main thread spins a big core. Sleeping briefly before the yield lets the core idle.
REX_MIDASM_HOOK(KfpYieldSleep, ()) {
  std::this_thread::sleep_for(std::chrono::microseconds(50));
}
REX_MIDASM_AT(KfpYieldSleep, 0x823D87FC, before);
