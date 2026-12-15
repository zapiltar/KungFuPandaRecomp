#!/usr/bin/env bash
# Build XenonAnalyse + XenonRecomp (host tools) into build/xenonrecomp.
# Applies patches/xenonrecomp/*.patch to the pinned submodule first (once).
# Needs clang >= 18, CMake >= 3.20 and Ninja. Override with CC/CXX/CMAKE env vars.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
CMAKE="${CMAKE:-cmake}"
XR="$ROOT/thirdparty/XenonRecomp"

for p in "$ROOT"/patches/xenonrecomp/*.patch; do
  if git -C "$XR" apply --reverse --check "$p" 2>/dev/null; then
    echo "already applied: $(basename "$p")"
  else
    git -C "$XR" apply "$p" && echo "applied: $(basename "$p")"
  fi
done

"$CMAKE" -S "$XR" -B "$ROOT/build/xenonrecomp" -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_C_COMPILER="${CC:-clang}" -DCMAKE_CXX_COMPILER="${CXX:-clang++}" \
  -DCMAKE_CXX_FLAGS="-include cstdlib -include cstring"   # bundled fmt misses <cstdlib> on newer libc++
"$CMAKE" --build "$ROOT/build/xenonrecomp" -j "$(nproc 2>/dev/null || echo 8)"
