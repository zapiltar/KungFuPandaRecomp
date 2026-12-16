// kfp - ReXGlue Recompiled Project
//
// Host hooks for Kung Fu Panda. Mid-function hooks (REX_MIDASM_HOOK / REX_MIDASM_AT, from
// <rex/ppc/midasm.h>) placed here are picked up by `rexglue codegen` (hook_sources = ["src"]).

#include "generated/default/kfp_funcs.h"

#include <chrono>
#include <thread>

#include <rex/ppc/midasm.h>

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
