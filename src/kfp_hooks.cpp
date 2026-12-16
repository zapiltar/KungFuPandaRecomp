// kfp - ReXGlue Recompiled Project
//
// Host hooks for Kung Fu Panda. Mid-function hooks (REX_MIDASM_HOOK / REX_MIDASM_AT, from
// <rex/ppc/midasm.h>) placed here are picked up by `rexglue codegen` (hook_sources = ["src"]).

#include "generated/default/kfp_funcs.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <thread>

#include <rex/kernel/guest_memory.h>
#include <rex/kernel/title_runtime.h>
#include <rex/logging/log_category.h>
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
  } else if (const int percent = kfp::RenderScalePercent();
             percent > 0 && percent < 100 && ((w == 1280 && h == 720) || (w == 640 && h == 368))) {
    // The scene, composite and front buffer textures are made at a fixed 720p (and a half-size
    // one); they follow the render size, or the picture lands in one corner of them.
    auto scale = [&](u32 v) { return std::max<u32>(8, (v * percent / 100 + 4) / 8 * 8); };
    width.u64 = scale(w);
    height.u64 = scale(h);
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
namespace kfp {
void NativeSurveyFrame();
}
REX_MIDASM_HOOK(KfpFramePace, ()) {
  kfp::NativeSurveyFrame();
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

// Render size. The game copies its 1280x720 back buffer size from a global into the Direct3D
// presentation parameters (0x826F9808) and sizes its passes from those, so scaling them here
// makes it draw smaller; the presenter upscales the front buffer to the screen. Kept to multiples
// of 8, the Xbox 360's tile granularity.
REX_MIDASM_HOOK(KfpRenderSize, (PPCRegister& width, PPCRegister& height)) {
  const int percent = kfp::RenderScalePercent();
  if (percent >= 100 || percent <= 0) {
    return;
  }
  auto scale = [&](u32 v) { return std::max<u32>(8, (v * percent / 100 + 4) / 8 * 8); };
  width.u64 = scale(width.u32);
  height.u64 = scale(height.u32);
  // The same size lives in the game's display information (0x81C20110), read by about 40
  // functions (composite, front buffer, UI); keep them in step. Guest memory is big-endian.
  if (auto* memory = rex::kernel::detail::GetProcessGuestMemory();
      memory) {
    (void)memory->Store<u32>(0x81C20110, __builtin_bswap32(width.u32));
    (void)memory->Store<u32>(0x81C20114, __builtin_bswap32(height.u32));
  }
}
REX_MIDASM_AT(KfpRenderSize, 0x826F9840, before, r10, r11);

// The front buffer the game hands to VdSwap is described as 1280x720 whatever the render size;
// at a smaller size only its top-left part is drawn, so the swap's texture fetch constant (on the
// stack, r4) gets the real size. Dword 2 holds width - 1 (bits 0-12) and height - 1 (13-25).
REX_MIDASM_HOOK(KfpSwapSize, (PPCRegister& fetch)) {
  const int percent = kfp::RenderScalePercent();
  auto* memory = rex::kernel::detail::GetProcessGuestMemory();
  if (percent >= 100 || percent <= 0 || !memory) {
    return;
  }
  const u32 address = fetch.u32 + 8;
  auto loaded = memory->Load<u32>(address);
  if (!loaded) {
    return;
  }
  u32 dword = __builtin_bswap32(*loaded);
  const u32 w = (dword & 0x1FFF) + 1, h = ((dword >> 13) & 0x1FFF) + 1;
  if (w != 1280 || h != 720) {
    return;
  }
  auto scale = [&](u32 v) { return std::max<u32>(8, (v * percent / 100 + 4) / 8 * 8); };
  dword = (dword & ~0x3FFFFFFu) | (scale(w) - 1) | ((scale(h) - 1) << 13);
  (void)memory->Store<u32>(address, __builtin_bswap32(dword));
}
REX_MIDASM_AT(KfpSwapSize, 0x822061C4, before, r4);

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
