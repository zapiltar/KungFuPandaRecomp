#!/usr/bin/env bash
# Compile generated/ppc/*.cpp to object files, as a check that the recompiled code builds.
#   tools/compile_ppc.sh x64     -> build/ppc-x64     (host clang; needs clang++ on PATH)
#   tools/compile_ppc.sh arm64   -> build/ppc-arm64   (Android NDK; set NDK_BIN to its llvm bin dir)
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
ARCH="${1:?x64 or arm64}"
case "$ARCH" in
  x64)   CXX="${CXX:-clang++}"; FLAGS="-march=x86-64-v3" ;;
  arm64) CXX="${NDK_BIN:?set NDK_BIN}/clang++"; FLAGS="--target=aarch64-linux-android33 -march=armv8.2-a" ;;
  *) echo "unknown arch $ARCH"; exit 1 ;;
esac
OUT="$ROOT/build/ppc-$ARCH"; rm -rf "$OUT"; mkdir -p "$OUT"
start=$(date +%s)
ls "$ROOT"/generated/ppc/*.cpp | xargs -P "${JOBS:-14}" -I{} sh -c '
  n=$(basename "{}" .cpp)
  "'"$CXX"'" '"$FLAGS"' -std=c++20 -O2 -fno-strict-aliasing -Wno-everything \
    -I "'"$ROOT"'/generated/ppc" -I "'"$ROOT"'/thirdparty/XenonRecomp/thirdparty/simde" \
    -c "{}" -o "'"$OUT"'/$n.o" 2> "'"$OUT"'/$n.err" || echo "FAIL $n"'
echo "$ARCH: $(ls "$OUT"/*.o 2>/dev/null | wc -l)/$(ls "$ROOT"/generated/ppc/*.cpp | wc -l) objects in $(( $(date +%s) - start ))s"
