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
  added by hand (u16 offset tables at `823D6168` and `824F0490`).
- Result: 139 C++ files, about 35k functions. The recompiler log is clean apart from
  177 data words at the end of `.text` (`828DEC68`–`828DEF44`). Everything compiles
  with no errors for x64 (clang 23) and for Android arm64 (NDK 30).
- Not done yet: setjmp/longjmp addresses (no fixed byte pattern; only needed if the
  game uses them).
- Not done yet: the new ops are untested at runtime. Check them against Xenia/real
  hardware semantics in M2.

**M2 — Boot on PC (headless)**
- Minimal kernel/XAM: memory, threads, events, file I/O mapped to the user's extracted
  disc, and the import thunks.
- Goal: reaches the main loop and logs its first file reads and D3D calls.
  No rendering yet.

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
