#!/usr/bin/env python3
"""Builds the on-device compiler: clang + lld for arm64 Android, from LLVM release sources.

    tools\\vsenv.bat call python tools/toolchain/build_llvm.py

Run through tools\\vsenv.bat (CMake and Ninja on PATH). Steps:
  1. host: llvm-tblgen, llvm-min-tblgen and clang-tblgen for Windows (llvm-mingw clang);
  2. android: one multi-call `llvm` binary (LLVM_TOOL_LLVM_DRIVER_BUILD) holding clang and lld,
     cross-built with the NDK. On the device it runs as `linker64 llvm clang ...` and
     `linker64 llvm ld.lld ...`: Android runs nothing from an app's data folder directly;
  3. android: compiler-rt builtins for aarch64.
Outputs land in build/toolchain/{host,android,builtins}.

The CMake options follow cod4-recomp's tools/toolchain/build_llvm.sh (GPL-3.0,
github.com/yassinsolim/cod4-recomp), adapted for a Windows host.
"""
import os
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
LLVM_VERSION = "21.1.8"
SRC = ROOT / "build/toolchain-src" / f"llvm-{LLVM_VERSION}"
OUT = ROOT / "build/toolchain"
NDK = Path(os.environ.get("KFP_NDK", r"D:\Claude\android-toolchain\sdk\ndk\30.0.16248370"))
HOST_LLVM = Path(os.environ.get("KFP_LLVM", r"D:\Claude\tools\llvm-mingw-20261104-ucrt-x86_64\bin"))
ANDROID_API = 33
JOBS = os.cpu_count() or 8


def run(cmd, log):
    print("+", " ".join(str(c) for c in cmd), flush=True)
    with open(log, "a", encoding="utf-8") as f:
        r = subprocess.run([str(c) for c in cmd], stdout=f, stderr=subprocess.STDOUT)
    if r.returncode:
        sys.exit(f"failed ({r.returncode}); see {log}")


COMMON = [
    "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
    "-DLLVM_TARGETS_TO_BUILD=AArch64",
    "-DLLVM_INCLUDE_TESTS=OFF", "-DLLVM_INCLUDE_EXAMPLES=OFF", "-DLLVM_INCLUDE_BENCHMARKS=OFF",
    "-DLLVM_INCLUDE_DOCS=OFF", "-DCLANG_INCLUDE_TESTS=OFF", "-DCLANG_INCLUDE_DOCS=OFF",
    "-DLLVM_ENABLE_ZLIB=OFF", "-DLLVM_ENABLE_ZSTD=OFF", "-DLLVM_ENABLE_LIBXML2=OFF",
    "-DLLVM_ENABLE_LIBEDIT=OFF", "-DLLVM_ENABLE_LIBPFM=OFF", "-DLLVM_ENABLE_TERMINFO=OFF",
    "-DLLVM_ENABLE_BINDINGS=OFF", "-DLLVM_ENABLE_PLUGINS=OFF",
    "-DCLANG_ENABLE_STATIC_ANALYZER=OFF", "-DCLANG_ENABLE_ARCMT=OFF",
    # no repository URL or commit in --version (the build tree sits inside this repository)
    "-DLLVM_APPEND_VC_REV=OFF",
]


def host():
    b = OUT / "host"
    log = OUT / "host.log"
    exe = lambda n: b / "bin" / f"{n}.exe"
    if all(exe(n).exists() for n in ("llvm-tblgen", "llvm-min-tblgen", "clang-tblgen")):
        return b
    b.mkdir(parents=True, exist_ok=True)
    run(["cmake", "-S", SRC / "llvm", "-B", b, *COMMON, "-DLLVM_ENABLE_PROJECTS=clang",
         f"-DCMAKE_C_COMPILER={HOST_LLVM / 'clang.exe'}",
         f"-DCMAKE_CXX_COMPILER={HOST_LLVM / 'clang++.exe'}",
         "-DCMAKE_C_COMPILER_TARGET=x86_64-w64-mingw32",
         "-DCMAKE_CXX_COMPILER_TARGET=x86_64-w64-mingw32",
         # static, so the tools run without llvm-mingw's libc++.dll on PATH
         "-DCMAKE_EXE_LINKER_FLAGS=-static"], log)
    run(["cmake", "--build", b, "--target", "llvm-tblgen", "llvm-min-tblgen", "clang-tblgen",
         "-j", JOBS], log)
    return b


def android(hostdir):
    b = OUT / "android"
    log = OUT / "android.log"
    b.mkdir(parents=True, exist_ok=True)
    if not (b / "build.ninja").exists():
        run(["cmake", "-S", SRC / "llvm", "-B", b, *COMMON,
             "-DLLVM_ENABLE_PROJECTS=clang;lld",
             f"-DCMAKE_TOOLCHAIN_FILE={NDK / 'build/cmake/android.toolchain.cmake'}",
             "-DANDROID_ABI=arm64-v8a", f"-DANDROID_PLATFORM=android-{ANDROID_API}",
             "-DANDROID_STL=c++_static",
             f"-DLLVM_TABLEGEN={hostdir / 'bin/llvm-tblgen.exe'}",
             f"-DLLVM_HEADERS_TABLEGEN={hostdir / 'bin/llvm-min-tblgen.exe'}",
             f"-DCLANG_TABLEGEN={hostdir / 'bin/clang-tblgen.exe'}",
             "-DLLVM_HOST_TRIPLE=aarch64-unknown-linux-android",
             f"-DLLVM_DEFAULT_TARGET_TRIPLE=aarch64-none-linux-android{ANDROID_API}",
             "-DLLVM_TOOL_LLVM_DRIVER_BUILD=ON",
             "-DLLVM_BUILD_TOOLS=OFF", "-DLLVM_BUILD_UTILS=OFF",
             "-DCLANG_DEFAULT_LINKER=lld", "-DCLANG_DEFAULT_CXX_STDLIB=libc++",
             "-DCLANG_DEFAULT_RTLIB=compiler-rt", "-DCLANG_DEFAULT_UNWINDLIB=libunwind",
             "-DCMAKE_EXE_LINKER_FLAGS=-Wl,-z,max-page-size=16384"], log)
    run(["cmake", "--build", b, "--target", "llvm-driver", "clang-resource-headers", "-j", JOBS], log)
    # Windows has no symlinks here: every tool name became a full copy of the multi-call binary.
    llvm = b / "bin/llvm"
    for p in (b / "bin").iterdir():
        if p != llvm and p.is_file() and p.stat().st_size == llvm.stat().st_size:
            p.unlink()
    return b


def builtins():
    b = OUT / "builtins"
    log = OUT / "builtins.log"
    b.mkdir(parents=True, exist_ok=True)
    if not (b / "build.ninja").exists():
        run(["cmake", "-S", SRC / "compiler-rt/lib/builtins", "-B", b, "-G", "Ninja",
             "-DCMAKE_BUILD_TYPE=Release",
             f"-DCMAKE_TOOLCHAIN_FILE={NDK / 'build/cmake/android.toolchain.cmake'}",
             "-DANDROID_ABI=arm64-v8a", f"-DANDROID_PLATFORM=android-{ANDROID_API}",
             "-DCOMPILER_RT_BUILD_BUILTINS=ON", "-DCOMPILER_RT_DEFAULT_TARGET_ONLY=ON",
             "-DCOMPILER_RT_BAREMETAL_BUILD=OFF",
             f"-DCMAKE_C_COMPILER_TARGET=aarch64-linux-android{ANDROID_API}",
             f"-DCMAKE_ASM_COMPILER_TARGET=aarch64-linux-android{ANDROID_API}"], log)
    run(["cmake", "--build", b, "-j", JOBS], log)
    return b


def main():
    OUT.mkdir(parents=True, exist_ok=True)
    steps = sys.argv[1:] or ["host", "android", "builtins"]
    hostdir = OUT / "host"
    if "host" in steps:
        hostdir = host()
    if "android" in steps:
        android(hostdir)
    if "builtins" in steps:
        builtins()
    print("done")


if __name__ == "__main__":
    main()
