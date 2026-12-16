#!/usr/bin/env python3
"""Lays out what the on-device compiler compiles against, from sources whose licences allow
giving it away (nothing is copied out of the Android NDK, which only runs the builds here).

    tools\\vsenv.bat call python tools/toolchain/build_sysroot.py     (after build_llvm.py)

Output: build/toolchain/data/
    sysroot/usr/include            Android's C library headers (AOSP bionic, ndk-r29-release)
    sysroot/usr/include/c++/v1     libc++ headers, configured as the NDK's (std::__ndk1), so code
                                   compiled on the device shares the libc++_shared.so in the APK
    sysroot/usr/lib/aarch64-linux-android/crtbegin_so.o, crtend_so.o
                                   the objects every shared library starts and ends with
    lib/clang/21/include           clang's own headers
    lib/clang/21/lib/linux/libclang_rt.builtins-aarch64-android.a
    licences/                      the notices of the above
The link on the device uses the phone's own libc/libm/libdl (/apex/com.android.runtime), so no
stub libraries are needed.

Follows the layout of cod4-recomp's tools/toolchain/build_sysroot.sh (GPL-3.0,
github.com/yassinsolim/cod4-recomp).
"""
import os
import shutil
import subprocess
import sys
import tarfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
LLVM_VERSION = "21.1.8"
CLANG_MAJOR = LLVM_VERSION.split(".")[0]
BIONIC_COMMIT = "a63b21091ada240d92f8ceadb1cabbdedaaab81b"  # ndk-r29-release
SRC = ROOT / "build/toolchain-src" / f"llvm-{LLVM_VERSION}"
BIONIC_DL = ROOT / "build/toolchain-src" / f"bionic-{BIONIC_COMMIT[:8]}"
OUT = ROOT / "build/toolchain"
NDK = Path(os.environ.get("KFP_NDK", r"D:\Claude\android-toolchain\sdk\ndk\30.0.16248370"))
NDK_BIN = NDK / "toolchains/llvm/prebuilt/windows-x86_64/bin"
API = 33
TRIPLE = "aarch64-linux-android"


def run(cmd, log=None):
    print("+", " ".join(str(c) for c in cmd), flush=True)
    if log:
        with open(log, "a", encoding="utf-8") as f:
            r = subprocess.run([str(c) for c in cmd], stdout=f, stderr=subprocess.STDOUT)
    else:
        r = subprocess.run([str(c) for c in cmd])
    if r.returncode:
        sys.exit(f"failed ({r.returncode})" + (f"; see {log}" if log else ""))


def copytree(src, dst):
    shutil.copytree(src, dst, dirs_exist_ok=True)


def main():
    data = OUT / "data"
    if data.exists():
        shutil.rmtree(data)
    inc = data / "sysroot/usr/include"
    lib = data / f"sysroot/usr/lib/{TRIPLE}"
    res = data / f"lib/clang/{CLANG_MAJOR}"
    for d in (inc, lib, res / "lib/linux", data / "licences"):
        d.mkdir(parents=True)

    # bionic sources (downloaded as gitiles archives)
    bionic = OUT / "bionic"
    for part in ("libc", "libm", "libdl"):
        if not (bionic / part).exists():
            (bionic / part).mkdir(parents=True)
            with tarfile.open(BIONIC_DL / f"{part}.tar.gz") as t:
                t.extractall(bionic / part, filter="data")

    # C library headers, laid out as bionic's build lays them out for the NDK
    copytree(bionic / "libc/include", inc)
    for part in ("asm-generic", "drm", "linux", "misc", "mtd", "rdma", "scsi", "sound", "video", "xen"):
        if (bionic / "libc/kernel/uapi" / part).exists():
            copytree(bionic / "libc/kernel/uapi" / part, inc / part)
    copytree(bionic / "libc/kernel/android/uapi/linux", inc / "linux")
    copytree(bionic / "libc/kernel/android/scsi/scsi", inc / "scsi")
    copytree(bionic / "libc/kernel/uapi/asm-arm64", inc / TRIPLE)
    for p in inc.rglob("*"):
        if p.is_file() and p.suffix != ".h":
            p.unlink()

    # start-up objects
    work = OUT / "crt"
    work.mkdir(exist_ok=True)
    clang = NDK_BIN / "clang.exe"
    common = bionic / "libc/arch-common/bionic"
    crt = [clang, f"--target={TRIPLE}{API}", "-nostdinc",
           "-isystem", NDK_BIN.parent / f"lib/clang/{CLANG_MAJOR}/include",
           f"-I{inc}", f"-I{inc / TRIPLE}", f"-I{bionic / 'libc'}", f"-I{bionic / 'libc/private'}",
           "-O2", "-fPIC", "-mbranch-protection=standard", "-Wall", "-Wno-gcc-compat", "-c"]
    run(crt + [common / "crtbegin_so.c", "-o", work / "crtbegin_so_c.o"])
    run(crt + [f"-DPLATFORM_SDK_VERSION={API}", common / "crtbrand.S", "-o", work / "crtbrand.o"])
    run([NDK_BIN / "ld.lld.exe", "-r", "-o", lib / "crtbegin_so.o", work / "crtbegin_so_c.o", work / "crtbrand.o"])
    run(crt + [common / "crtend_so.S", "-o", lib / "crtend_so.o"])

    # libc++ headers, configured with the NDK's names (std::__ndk1)
    rt = OUT / "runtimes"
    rt_inst = OUT / "runtimes-install"
    log = OUT / "runtimes.log"
    if not (rt / "build.ninja").exists():
        run(["cmake", "-S", SRC / "runtimes", "-B", rt, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
             f"-DCMAKE_TOOLCHAIN_FILE={NDK / 'build/cmake/android.toolchain.cmake'}",
             "-DANDROID_ABI=arm64-v8a", f"-DANDROID_PLATFORM=android-{API}", "-DANDROID_STL=none",
             "-C", SRC / "libcxx/cmake/caches/AndroidNDK.cmake",
             "-DLLVM_ENABLE_RUNTIMES=libcxx;libcxxabi",
             "-DLIBCXX_INCLUDE_TESTS=OFF", "-DLIBCXX_INCLUDE_BENCHMARKS=OFF",
             "-DLIBCXXABI_INCLUDE_TESTS=OFF", "-DLIBCXX_HARDENING_MODE=none",
             "-DLIBCXX_ENABLE_TIME_ZONE_DATABASE=OFF",
             f"-DCMAKE_INSTALL_PREFIX={rt_inst}"], log)
    run(["cmake", "--build", rt, "--target", "install-cxx-headers", "install-cxxabi-headers"], log)
    copytree(rt_inst / "include/c++/v1", inc / "c++/v1")
    # The site config lands per target with some caches; keep it next to the headers.
    for cfg in rt_inst.rglob("__config_site"):
        shutil.copy(cfg, inc / "c++/v1/__config_site")

    # clang's headers and builtins
    copytree(OUT / f"android/lib/clang/{CLANG_MAJOR}/include", res / "include")
    found = list((OUT / "builtins").rglob("libclang_rt.builtins-aarch64-android.a"))
    if not found:
        sys.exit("builtins not built; run build_llvm.py builtins first")
    shutil.copy(found[0], res / "lib/linux")

    # notices
    shutil.copy(SRC / "llvm/LICENSE.TXT", data / "licences/LLVM-LICENSE.TXT")
    for part in ("libc", "libm", "libdl"):
        if (bionic / part / "NOTICE").exists():
            shutil.copy(bionic / part / "NOTICE", data / f"licences/bionic-{part}-NOTICE")

    total = sum(p.stat().st_size for p in data.rglob("*") if p.is_file())
    print(f"sysroot: {data} ({total / 1e6:.1f} MB)")


if __name__ == "__main__":
    main()
