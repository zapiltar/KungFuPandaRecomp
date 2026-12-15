# Plan

Each milestone is reviewed before the next one starts.

## What we know about the game

- Developer Luxoflux, publisher Activision, 2008. Uses Luxoflux's own engine.
- `default.xex` (11.4 MB) is the only executable. It has no DLLs or XEX patches on the disc.
- Image base `0x82000000`, image size `0xCB0000`, entry point `0x823DA3A0`.
- AES encrypted, basic compression.
- Imports only `xboxkrnl.exe` and `xam.xex`.
- Static libs (XDK 2.0.6534): XAPILIB, D3DX9, XGRAPHC, XBOXKRNL, XONLINE, XMP, XMEDIA,
  LIBCPMT, XNET, D3D9LTCG, XAUDLTCG.
- Disc data:
  - Audio is FMOD Designer: 285 `.fsb` banks and 155 `.fev` event files. The banks are
    probably XMA inside, so this needs checking.
  - 28 `.wmv` cutscenes, played back through XMEDIA.
  - 314 `.lxb` files (Luxoflux binary data), 36 `.apk` archives and 23 `.gfx` files
    (Scaleform UI).
  - Five languages: eng, ger, ita, spa, swe.

## Reference projects

| Project | Why it matters |
|---|---|
| [hedge-dev/XenonRecomp](https://github.com/hedge-dev/XenonRecomp) | PPC → C++ recompiler (MIT) |
| [hedge-dev/XenosRecomp](https://github.com/hedge-dev/XenosRecomp) | Xenos shader → HLSL/SPIR-V |
| [yassinsolim/cod4-recomp](https://github.com/yassinsolim/cod4-recomp) | Runs on the AYN Thor; Vulkan runtime; on-device build from the user's ISO (GPL-3.0) |
| [deivid22srk/ForzaHorizon2Recomp-Android](https://github.com/deivid22srk/ForzaHorizon2Recomp-Android) | Offline shader conversion; Gradle APK layout (MIT) |
| [MisterAlex95/Xrecomp](https://github.com/MisterAlex95/Xrecomp) | Game-agnostic on-device pipeline (MIT) |
| [udarmolota/ME1Recomp](https://github.com/udarmolota/ME1Recomp) | Shared runtime pattern (SoDRecomp/DAORecomp) |
| [rexglue/rexglue-sdk](https://github.com/rexglue/rexglue-sdk) | Most widely used 360 recomp SDK; licence and Android support not yet verified |
| UnleashedRecomp | Original XenonRecomp-based PC port; reference for kernel/XAM behaviour |

## Milestones

**M0 — Dump tooling (done)**
`xiso.py` reads the disc image and `xex_info.py` reads the XEX header.

**M1 — Recompile on PC (done 2026-12-15)**
- XenonRecomp is pinned at `ddd128b`, plus
  `patches/xenonrecomp/0001-integer-vmx-and-cr-ops.patch`. The patch adds 29 ops that
  KFP uses and upstream lacks:
  - integer VMX: `vslh`, `vsrah`, `vsubshs`, `vspltish`, `vaddsws`, `vpk*`, `vcmp*h`,
    `vctuxs`, `vrfip`, `vsel128`, …
  - CR/GPR ops: `cror`, `crorc`, `eqv`
  - the CR6 update on `vcmpgtuh.`

  About 7,300 call sites use these ops, mostly media-codec code at
  `0x8265xxxx`–`0x826Dxxxx` and in the `.embsec_*` sections.
- `config/kfp.toml` holds the save/restore helper addresses (found by `tools/xexscan`)
  and 49 explicit function bounds (from `tools/fix_switch_funcs.py`). Those bounds cover
  leaf functions without `.pdata` entries, where XenonRecomp's analyser stops at
  `bctr`.
- `config/kfp_switch_tables.toml` holds the 493 jump tables XenonAnalyse found, plus 2
  added by hand (u16 offset tables at `823D6168` and `824F0490`). In M2, 92 more
  absolute tables were added from `tools/find_missed_switches.py`. These are tables
  whose bound check the compiler hoisted, or that are reached from another block.
  Without them a `switch` became a call to an unknown address.
- Result: 139 C++ files, about 35k functions. The recompiler log is clean apart from
  177 data words at the end of `.text` (`828DEC68`–`828DEF44`). Everything compiles
  with no errors for x64 (clang 23) and for Android arm64 (NDK 30).
- Not done yet: setjmp/longjmp addresses (no fixed byte pattern; only needed if the
  game uses them).
- Not done yet: the new ops are untested at runtime. Check them against Xenia/real
  hardware semantics in M2.

**M2 — Boot on PC (headless) (done 2026-12-15)**
- The runtime is in `runtime/`. The kernel/XAM layer is vendored from UnleashedRecomp
  (GPL-3.0, see NOTICE), trimmed and extended:
  - one wait engine for events, semaphores, mutants and threads, with real and absolute
    timeouts and wait-any/wait-all;
  - NT file I/O over the extracted disc (case-insensitive index; `game:`/`d:` map to
    the disc and every other drive to `user/`);
  - a virtual-memory allocator;
  - `sprintf`/`vsprintf`/`_vsnprintf` with Xbox varargs;
  - a null XAudio driver that runs the game's mixer callback at 48 kHz;
  - XMA context stubs;
  - `RtlTimeToTimeFields` and `RtlNtStatusToDosError`.
- `kfp/video_headless.cpp` is a fake GPU. It drains the PM4 ring buffer, follows
  indirect buffers and performs the fence writes. Those are `EVENT_WRITE_SHD` with the
  address's endian bits, plus the scratch-register write-back, which is always
  big-endian and is D3D's interrupt mailbox. It also raises command-buffer and 60 Hz
  vblank interrupts.
- The loader copies the decrypted image to `0x82000000`, points the IAT slots at
  their thunks and gives the 10 kernel variables runtime memory. `KeTimeStampBundle`
  ticks every 1 ms.
- Result: the game boots, plays the Luxoflux, DreamWorks and Activision movies, loads
  the UI, HUD and front-end level, and loops in the title-screen attract movie. In a
  60 s run that is about 6,000 frames, 600k draw calls and 77 files, with no crash.
- Fixed along the way:
  - o1heap is pinned to v2: v3's `__builtin_clzl` is 32-bit on Windows, and heap.cpp
    relies on v2's header layout.
  - Closing the handle of a running thread no longer joins that thread.
  - Pseudo-handles are no longer treated as kernel objects.
- Still open:
  - The guest runs uncapped at about 100 fps: `VdSwap` doesn't wait for vblank. This
    belongs to M3's presentation work.
  - `XMsgStartIORequestEx` is still a stub.
  - The new VMX ops are still unverified against hardware.

**M3 — Graphics**
- Translate the shaders offline (XenosRecomp or a SPIR-V path) and build a Vulkan
  backend for the D3D9-on-Xenos calls: textures, tiling, EDRAM resolves.
- Goal: the front-end menu renders on PC.

**M4 — Android / AYN Thor**
- Gradle + NDK APK, Vulkan on the Adreno 740, gamepad input from the Thor's controller,
  and storage access to the user's ISO.
- Decide between building on PC and building on the device (the CoD4 approach: a
  bundled clang compiles in about 2 minutes on the Thor).
- Goal: the menu runs on the Thor.

**M5 — Audio, video and saves**
- FMOD/XMA decode, WMV cutscenes and save data.
- Goal: the first level is playable with sound.

**M6 — Polish**
- Full playthrough, 60 fps or higher, resolution scaling, Thor dual-screen extras
  (optional), and a release build.

## Rules

- Never commit game files, decrypted XEXs, generated C++ or converted shaders.
  `.gitignore` covers these paths.
- All working files live on the GAMEDEV drive (`D:`), under `game/`, `generated/` and
  `build/`. The ISO is only ever read.
