@echo off
rem Builds build\wincap.exe. Run through tools\vsenv.bat.
cd /d %~dp0..\..
if not exist build mkdir build
"%KFP_LLVM%\clang++.exe" --target=x86_64-pc-windows-msvc -fuse-ld=link -std=c++20 -O2 ^
  -DUNICODE -D_UNICODE -DWIN32_LEAN_AND_MEAN -DNOMINMAX ^
  tools\wincap\wincap.cpp -o build\wincap.exe ^
  -ld3d11 -ldxgi -lwindowsapp -lole32 -lwindowscodecs -luser32
