# Kung Fu Panda Recompiled (Android)

An unofficial static recompilation of **DreamWorks Kung Fu Panda** (Xbox 360, 2008)
to native Android arm64. The primary target is the **AYN Thor Pro** (Snapdragon 8 Gen 2,
Adreno 740, Android 13, Vulkan).

> **Status: M3 done.** On PC, built on the [ReXGlue SDK](https://github.com/rexglue/rexglue-sdk),
> the game renders through Vulkan: the logo movies, the title screen ("Press START button")
> and the attract loop. Next is M4: the Android build for the AYN Thor, with a Start+Select
> options menu (FPS, render resolution, button binding). See [docs/PLAN.md](docs/PLAN.md).

## You need your own game

This repository contains **no game code, data or assets**. To build it you need your own
dump of the Xbox 360 disc (an `.iso`). The tools read the executable and data from your
image, and the recompiled code is generated on your machine. That generated code is never
committed or distributed.

Supported dump:

| Field     | Value                          |
|-----------|--------------------------------|
| Title ID  | `415607F2`                     |
| Media ID  | `447BEEBA`                     |
| Version   | `0.0.0.5` (disc 1/1)           |
| XEX       | `default.xex`, 11,415,552 bytes (`Panda_Final.exe`) |
| XDK       | 2.0.6534                       |

Other regions or revisions will be added once they are checked.

## How it works

1. **Disc reading**: `tools/xiso.py` reads the XDVDFS image directly, with no mounting or
   third-party extractor.
2. **CPU**: [XenonRecomp](https://github.com/hedge-dev/XenonRecomp) translates the
   PowerPC code in `default.xex` to C++, which is compiled for arm64 with the Android NDK.
3. **GPU**: Xenos shaders are translated offline to SPIR-V and drawn with Vulkan.
4. **Runtime**: a small `xboxkrnl` / `xam` layer, with FMOD/XMA audio, WMV cutscenes,
   controller input and saves.

The approach follows the existing 360 → Android recomps, in particular
[cod4-recomp](https://github.com/yassinsolim/cod4-recomp), the first one shown running on
the AYN Thor.

## Recompiling (PC, M1)

Needs clang 18 or newer (tested with llvm-mingw clang 23), CMake, Ninja and Python 3.11
or newer. The arm64 check also needs the Android NDK (tested with r30).

```sh
git submodule update --init --recursive
python tools/xiso.py extract "Kung Fu Panda.iso" game --only default.xex
python tools/xex_info.py game/default.xex          # check title 415607F2 / media 447BEEBA
tools/build_xenonrecomp.sh                         # applies patches/xenonrecomp, builds the tools
build/xenonrecomp/XenonRecomp/XenonRecomp config/kfp.toml thirdparty/XenonRecomp/XenonUtils/ppc_context.h
tools/compile_ppc.sh x64                           # or: NDK_BIN=... tools/compile_ppc.sh arm64
```

## Building and running on PC with ReXGlue (M3)

You need the whole disc extracted to `game/`, Visual Studio Build Tools (MSVC + Windows
SDK) and an llvm-mingw clang 22 or later. `tools/vsenv.bat` sets up the environment; edit
`KFP_VS` / `KFP_LLVM` at its top, or set them, if your paths differ.

```bat
git submodule update --init --recursive thirdparty/rexglue-sdk
tools\vsenv.bat call tools\rexsdk_configure.bat
tools\vsenv.bat call tools\rexsdk_build.bat Release rexglue
thirdparty\rexglue-sdk\out\win-amd64\Release\rexglue.exe codegen kfp_manifest.toml
tools\vsenv.bat call tools\kfp_build.bat
```

`kfp_build.bat` applies `patches/rexglue-sdk/*.patch` to the SDK, configures the
`win-amd64-llvm-mingw` preset once, and builds
`out/build/win-amd64-llvm-mingw/RelWithDebInfo/kfp.exe`. Run it with
`--title.game_root=<path to game>`, or use `tools/run_kfp.ps1`, which:
- opens a 1280x720 window that never takes focus, so it never grabs your mouse or
  keyboard, and is muted while unfocused;
- saves screenshots of that window only, with `build\wincap.exe` (`tools/wincap`,
  Windows Graphics Capture);
- with `-SampleAt N`, samples every thread's stack with `build\stacksample.exe`
  (`tools/stacksample`).

Logs, saves and caches go to `build/kfprun`.

## Running headless (PC, M2, kept as reference)

The runtime needs the whole disc extracted to `game/`, plus the decrypted image:

```sh
python tools/xiso.py extract "Kung Fu Panda.iso" game
build/xexscan game/default.xex --dump game/default.image.bin
tools/build_runtime.sh                              # -> build/kfp_headless.exe
build/kfp_headless.exe --seconds 60                 # log: build/kfp_headless.log
```

Every second it logs a heartbeat: files opened, `VdSwap` count (frames), audio frames,
and the fake GPU's packet, draw and interrupt counters. When the time limit is reached it
dumps the guest threads: each thread's wait state, its guest LR and the callers found by
walking the guest stack. A crash prints `exe+0x...`, which `tools/symbolize.sh`
resolves. Set `KFP_PM4_TRACE=1` to log the first 4,000 GPU command packets.

Other tools:
- `tools/xexscan`: decrypts the XEX and finds the register save/restore helpers. It can
  also dump the decrypted image.
- `tools/fix_switch_funcs.py`: rebuilds the explicit function bounds in
  `config/kfp.toml` from a recompiler log.
- `tools/find_missed_switches.py`: finds absolute jump tables that XenonAnalyse missed
  (hoisted bound checks, tables reached from another block). It prints `[[switch]]`
  entries for `config/kfp_switch_tables.toml`.

## Licence

GPL-3.0, see [LICENSE](LICENSE). Kung Fu Panda is a trademark of DreamWorks Animation;
the game was published by Activision. This project is not affiliated with either.
