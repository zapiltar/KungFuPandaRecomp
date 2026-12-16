#!/usr/bin/env python3
"""Packs the on-device toolchain into the download the app fetches on its first build.

    python tools/toolchain/package.py [--url URL]      (after build_llvm.py and build_sysroot.py)

Output: build/toolchain/package/
    kfp-toolchain-<version>.zip   bin/llvm (clang + lld), sysroot/, lib/clang/21/, licences/
    toolchain.properties          version, url, sha256, size: copied into the APK by
                                  tools/android/build_apk.py, so the app knows what to fetch
None of it comes from the game or the Android NDK.
"""
import argparse
import hashlib
import subprocess
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
OUT = ROOT / "build/toolchain"
NDK_BIN = Path(r"D:\Claude\android-toolchain\sdk\ndk\30.0.16248370\toolchains\llvm\prebuilt\windows-x86_64\bin")
# Raise with any change to what the package holds; the app re-downloads on a new version.
VERSION = "1"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--url", default="",
                    help="where the app downloads the package from")
    args = ap.parse_args()

    pkg = OUT / "package"
    pkg.mkdir(parents=True, exist_ok=True)
    llvm = OUT / "android/bin/llvm"
    stripped = pkg / "llvm"
    subprocess.run([str(NDK_BIN / "llvm-strip.exe"), "--strip-all", "-o", str(stripped), str(llvm)], check=True)

    name = f"kfp-toolchain-{VERSION}.zip"
    out = pkg / name
    data = OUT / "data"
    with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
        z.write(stripped, "bin/llvm")
        for p in sorted(data.rglob("*")):
            if p.is_file():
                z.write(p, p.relative_to(data).as_posix())
        z.writestr("VERSION.txt", VERSION + "\n")
    stripped.unlink()

    sha = hashlib.sha256(out.read_bytes()).hexdigest()
    (pkg / "toolchain.properties").write_text(
        f"version={VERSION}\nurl={args.url}\nsha256={sha}\nsize={out.stat().st_size}\n", encoding="utf-8")
    print(f"{out} ({out.stat().st_size / 1e6:.1f} MB) sha256={sha}")


if __name__ == "__main__":
    main()
