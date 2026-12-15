#!/usr/bin/env bash
# tools/symbolize.sh 0x<exe offset> [...]
# Resolves the "exe+0x..." offsets in a kfp_headless crash report to functions and source
# lines (needs llvm-symbolizer on PATH; llvm-mingw ships it).
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
for off in "$@"; do
  llvm-symbolizer --obj="$ROOT/build/kfp_headless.exe" "$(printf '0x%X' $((0x140000000 + off)))"
done
