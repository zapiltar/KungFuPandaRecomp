#!/usr/bin/env python3
"""Packages the Android build into an APK without Gradle.

    python tools/android/build_apk.py [--libs DIR ...] [--out build/android/kfp.apk]

Steps: javac (SDL's Java layer + android/src) -> d8 -> aapt2 compile/link (manifest,
res) -> add classes.dex and lib/arm64-v8a/*.so -> zipalign -> apksigner.

The .so files come from the folders given with --libs (default: the SDK's Android output
folder and out/build/android-arm64), plus the NDK's libc++_shared.so. The APK is signed with
a debug key in build/android/debug.keystore, made on first use with keytool.

A test APK that contains libkfp.so built from generated code contains code derived from
the game: never publish one. The release APK carries no game code (see docs/PLAN.md, M4).
"""
import argparse
import os
import shutil
import subprocess
import sys
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
TOOLCHAIN = Path(os.environ.get("KFP_ANDROID", r"D:\Claude\android-toolchain"))
SDK = TOOLCHAIN / "sdk"
BUILD_TOOLS = SDK / "build-tools" / "36.0.0"
PLATFORM_JAR = SDK / "platforms" / "android-36" / "android.jar"
NDK = SDK / "ndk" / "30.0.16248370"
JDK_BIN = TOOLCHAIN / "jdk" / "bin"
SDL_JAVA = ROOT / "thirdparty/rexglue-sdk/thirdparty/sdl3/android-project/app/src/main/java"
APP = ROOT / "android"


def run(cmd, **kw):
    print("+", " ".join(str(c) for c in cmd), flush=True)
    subprocess.run([str(c) for c in cmd], check=True, **kw)


def tool(name):
    for ext in ("", ".exe", ".bat"):
        p = BUILD_TOOLS / (name + ext)
        if p.exists():
            return p
    sys.exit(f"missing build tool {name} in {BUILD_TOOLS}")


SDK = ROOT / "thirdparty/rexglue-sdk"


def make_kit(out):
    """What the device build needs besides the compiler: SDK/third-party headers, our own
    sources, the manifest and the SDK's static libraries. None of it comes from the game."""
    def add_tree(z, src, prefix, headers_only=True):
        for p in sorted(Path(src).rglob("*")):
            if p.is_file() and (not headers_only or p.suffix in (".h", ".hpp", ".inl", ".inc")):
                z.write(p, f"{prefix}/{p.relative_to(src).as_posix()}")
    with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as z:
        add_tree(z, SDK / "include", "include/sdk")
        add_tree(z, ROOT / "out/build/android-arm64/rexglue-sdk/include", "include/gen")
        add_tree(z, SDK / "thirdparty/imgui", "include/imgui")
        add_tree(z, SDK / "thirdparty/simde", "include/simde")
        for f in ("main.cpp", "kfp_hooks.cpp", "kfp_menu.cpp", "kfp_menu.h"):
            z.write(ROOT / "src" / f, f"src/{f}")
        z.write(ROOT / "kfp_manifest.toml", "kfp_manifest.toml")
        for lib in ("librexxenos.a", "libxxhash.a"):
            z.write(SDK / "out/linux-arm64" / lib, f"lib/{lib}")
    print(f"  kit.zip: {out.stat().st_size / 1e6:.1f} MB")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--libs", action="append", type=Path,
                    help="folder with .so files to package (repeatable)")
    ap.add_argument("--out", type=Path, default=ROOT / "build/android/kfp.apk")
    ap.add_argument("--with-game-code", action="store_true",
                    help="also package libkfp.so built on the PC (contains game code: private "
                         "test builds only, never publish)")
    ap.add_argument("--toolchain", type=Path, default=ROOT / "build/toolchain/package/toolchain.properties",
                    help="toolchain.properties written by tools/toolchain/package.py")
    ap.add_argument("--no-bundled-toolchain", action="store_true",
                    help="leave the compiler out of the APK (the app downloads it instead)")
    ap.add_argument("--debuggable", action="store_true",
                    help="mark the APK debuggable (test builds only: lets adb run-as reach its folder)")
    ap.add_argument("--exclude", action="append", default=[],
                    help="library file names to leave out")
    args = ap.parse_args()
    libs_dirs = args.libs or [ROOT / "thirdparty/rexglue-sdk/out/linux-arm64",
                              ROOT / "out/build/android-arm64"]

    work = ROOT / "build/android/apk-work"
    if work.exists():
        shutil.rmtree(work)
    (work / "classes").mkdir(parents=True)
    (work / "dex").mkdir()

    # Java
    sources = [str(p) for p in SDL_JAVA.rglob("*.java")] + [str(p) for p in (APP / "src").rglob("*.java")]
    argfile = work / "sources.txt"
    argfile.write_text("\n".join(f'"{s}"'.replace("\\", "/") for s in sources))
    run([JDK_BIN / "javac", "-encoding", "UTF-8", "--release", "17", "-nowarn",
         "-classpath", PLATFORM_JAR, "-d", work / "classes", f"@{argfile}"])
    classes = [str(p) for p in (work / "classes").rglob("*.class")]
    d8_args = work / "d8.txt"
    d8_args.write_text("\n".join(classes))
    run([tool("d8"), "--release", "--min-api", "33", "--lib", PLATFORM_JAR,
         "--output", work / "dex", f"@{d8_args}"])

    # Assets: the SDK kit the device build compiles against, and where to get the compiler
    assets = work / "assets"
    assets.mkdir()
    make_kit(assets / "kit.zip")
    # Where the app finds each shader on the disc (tools/shader_recipe.py); no shader code.
    shutil.copy(ROOT / "android" / "assets" / "shader_recipe.bin", assets / "shader_recipe.bin")
    if args.toolchain.exists():
        shutil.copy(args.toolchain, assets / "toolchain.properties")
        # The compiler itself goes in the APK too (aapt2 stores .zip files uncompressed), so
        # the app needs no download; the app falls back to the url only without it.
        version = next(l.split("=", 1)[1].strip() for l in args.toolchain.read_text().splitlines()
                       if l.startswith("version="))
        bundled = args.toolchain.parent / f"kfp-toolchain-{version}.zip"
        if bundled.exists() and not args.no_bundled_toolchain:
            shutil.copy(bundled, assets / "toolchain.zip")
        elif not args.no_bundled_toolchain:
            print(f"warning: {bundled} missing; the APK must download the compiler")
    else:
        print(f"warning: {args.toolchain} missing; the APK cannot build the game on the device")

    # Resources and manifest
    run([tool("aapt2"), "compile", "--dir", APP / "res", "-o", work / "res.zip"])
    unsigned = work / "unsigned.apk"
    run([tool("aapt2"), "link", "-I", PLATFORM_JAR, "--manifest", APP / "AndroidManifest.xml",
         "-o", unsigned, work / "res.zip", "-A", assets, "--min-sdk-version", "33", "--target-sdk-version", "35"]
        + (["--debug-mode"] if args.debuggable else []))

    # Code and native libraries (stored uncompressed and page aligned)
    so_files = {}
    for d in libs_dirs:
        for p in sorted(Path(d).glob("*.so")):
            if p.name in args.exclude or (p.name == "libkfp.so" and not args.with_game_code):
                continue
            so_files[p.name] = p
    # The recompiler, run by the device build; only files named lib*.so in the APK may be run.
    so_files["librexglue_cli.so"] = ROOT / "thirdparty/rexglue-sdk/out/linux-arm64/rexglue"
    cxx = NDK / "toolchains/llvm/prebuilt/windows-x86_64/sysroot/usr/lib/aarch64-linux-android/libc++_shared.so"
    so_files["libc++_shared.so"] = cxx
    strip = NDK / "toolchains/llvm/prebuilt/windows-x86_64/bin/llvm-strip.exe"
    stripped = work / "lib"
    stripped.mkdir()
    with zipfile.ZipFile(unsigned, "a") as z:
        z.write(work / "dex/classes.dex", "classes.dex")
        for name, p in sorted(so_files.items()):
            out = stripped / name
            run([strip, "--strip-debug", "-o", out, p])
            z.write(out, f"lib/arm64-v8a/{name}", compress_type=zipfile.ZIP_STORED)
            print(f"  {name}: {out.stat().st_size / 1e6:.1f} MB")

    aligned = work / "aligned.apk"
    run([tool("zipalign"), "-f", "-P", "16", "4", unsigned, aligned])

    keystore = ROOT / "build/android/debug.keystore"
    if not keystore.exists():
        run([JDK_BIN / "keytool", "-genkeypair", "-keystore", keystore, "-storepass", "android",
             "-keypass", "android", "-alias", "kfpdebug", "-keyalg", "RSA", "-keysize", "2048",
             "-validity", "10000", "-dname", "CN=KFP Recompiled debug"])
    args.out.parent.mkdir(parents=True, exist_ok=True)
    run([tool("apksigner"), "sign", "--ks", keystore, "--ks-pass", "pass:android",
         "--key-pass", "pass:android", "--out", args.out, aligned])
    print(f"APK: {args.out} ({args.out.stat().st_size / 1e6:.1f} MB)")


if __name__ == "__main__":
    main()
