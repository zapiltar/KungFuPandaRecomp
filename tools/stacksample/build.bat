@echo off
rem Builds build\stacksample.exe. Run through tools\vsenv.bat.
cd /d %~dp0..\..
if not exist build mkdir build
"%KFP_LLVM%\clang++.exe" --target=x86_64-pc-windows-msvc -fuse-ld=link -std=c++20 -O2 ^
  -DUNICODE -D_UNICODE -DNOMINMAX tools\stacksample\stacksample.cpp -o build\stacksample.exe -ldbghelp
