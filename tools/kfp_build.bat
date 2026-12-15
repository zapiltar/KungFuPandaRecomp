@echo off
rem Configure (first time) and build the KFP ReXGlue project with the llvm-mingw preset.
rem   tools\vsenv.bat call tools\kfp_build.bat [debug|release|relwithdebinfo]
rem Applies patches\rexglue-sdk\*.patch to the SDK submodule first (once).
cd /d %~dp0..
for %%P in (patches\rexglue-sdk\*.patch) do (
  git -C thirdparty\rexglue-sdk apply --reverse --check "%CD%\%%P" >nul 2>&1 || (
    echo applying %%P
    git -C thirdparty\rexglue-sdk apply --whitespace=nowarn "%CD%\%%P" || exit /b 1
  )
)
set CFG=%1
if "%CFG%"=="" set CFG=relwithdebinfo
if not exist out\build\win-amd64-llvm-mingw\build.ninja (
  cmake --preset win-amd64-llvm-mingw || exit /b 1
)
cmake --build --preset win-amd64-llvm-mingw-%CFG%
