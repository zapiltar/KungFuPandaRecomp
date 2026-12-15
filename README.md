# Kung Fu Panda Recompiled (Android)

An unofficial static recompilation of **DreamWorks Kung Fu Panda** (Xbox 360, 2008)
to native Android arm64. The primary target is the **AYN Thor Pro** (Snapdragon 8 Gen 2,
Adreno 740, Android 13, Vulkan).

> **Status: research / scaffolding.** Nothing runs yet. See [docs/PLAN.md](docs/PLAN.md).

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

## Tools available now

```sh
python tools/xiso.py list    "Kung Fu Panda.iso"
python tools/xiso.py extract "Kung Fu Panda.iso" game --only default.xex
python tools/xex_info.py     game/default.xex
```

## Licence

GPL-3.0, see [LICENSE](LICENSE). Kung Fu Panda is a trademark of DreamWorks Animation;
the game was published by Activision. This project is not affiliated with either.
