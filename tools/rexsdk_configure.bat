@echo off
rem Configure the ReXGlue SDK (thirdparty\rexglue-sdk) for Windows x64 with llvm-mingw's
rem clang targeting the MSVC ABI and MSVC's link.exe. Build dir: build\rexsdk.
rem Run through tools\vsenv.bat.
cd /d %~dp0..
cmake -S thirdparty\rexglue-sdk -B build\rexsdk -G "Ninja Multi-Config" ^
  -DCMAKE_C_COMPILER=%KFP_LLVM%/clang.exe -DCMAKE_CXX_COMPILER=%KFP_LLVM%/clang++.exe ^
  -DCMAKE_C_COMPILER_TARGET=x86_64-pc-windows-msvc -DCMAKE_CXX_COMPILER_TARGET=x86_64-pc-windows-msvc ^
  -DCMAKE_LINKER_TYPE=MSVC ^
  -DCMAKE_C_FLAGS=-march=x86-64-v2 -DCMAKE_CXX_FLAGS=-march=x86-64-v2 -DCMAKE_CXX_STANDARD=23 ^
  "-DCMAKE_CONFIGURATION_TYPES=Debug;Release;RelWithDebInfo" -DCMAKE_CROSS_CONFIGS=all
