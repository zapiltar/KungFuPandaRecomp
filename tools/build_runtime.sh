#!/usr/bin/env bash
# Build the headless runtime (M2) for the PC host:
#   tools/build_runtime.sh            -> build/kfp_headless.exe
# Needs: generated/ppc (tools: XenonRecomp, see README), build/ppc-x64/*.o (tools/compile_ppc.sh x64),
# clang++/clang on PATH (llvm-mingw on Windows).
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
CXX="${CXX:-clang++}"; CC="${CC:-clang}"
OUT="$ROOT/build/runtime-x64"; mkdir -p "$OUT"
TP="$ROOT/thirdparty/XenonRecomp/thirdparty"
INC=(-I "$ROOT/runtime" -I "$ROOT/generated/ppc" -I "$ROOT/thirdparty/XenonRecomp/XenonUtils"
     -I "$TP/simde" -I "$TP/fmt/include" -I "$TP/xxHash" -I "$ROOT/thirdparty/o1heap")
DEFS=(-DFMT_HEADER_ONLY -DXXH_INLINE_ALL -DNOMINMAX -D_CRT_SECURE_NO_WARNINGS)
FLAGS=(-march=x86-64-v3 -O2 -g -fno-strict-aliasing -Wno-everything)

SRCS=$(cd "$ROOT/runtime" && ls kernel/*.cpp cpu/*.cpp kfp/*.cpp)
fail=0
for s in $SRCS; do
  o="$OUT/$(echo "$s" | tr '/' '_' | sed 's/\.cpp$/.o/')"
  if [ ! -f "$o" ] || [ "$ROOT/runtime/$s" -nt "$o" ] || [ -n "${REBUILD:-}" ]; then
    echo "  CXX $s"
    "$CXX" -std=c++20 "${FLAGS[@]}" "${DEFS[@]}" "${INC[@]}" -c "$ROOT/runtime/$s" -o "$o" 2> "$o.err" || { echo "FAIL $s"; head -30 "$o.err"; fail=1; }
  fi
done
"$CC" -std=c11 -O2 "${FLAGS[@]}" -I "$ROOT/thirdparty/o1heap" -c "$ROOT/thirdparty/o1heap/o1heap.c" -o "$OUT/o1heap.o"
[ $fail = 0 ] || exit 1
echo "  LINK kfp_headless.exe"
"$CXX" -o "$ROOT/build/kfp_headless.exe" "$OUT"/*.o "$ROOT"/build/ppc-x64/*.o -static -Wl,--stack,8388608 2> "$OUT/link.err" || { grep -o "undefined symbol: [^ ]*" "$OUT/link.err" | sort -u | head -60; head -20 "$OUT/link.err"; exit 1; }
echo "built build/kfp_headless.exe"
