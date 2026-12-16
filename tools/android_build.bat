@echo off
rem Cross-compile the KFP ReXGlue project for Android arm64-v8a (API 33, the Thor runs 13).
rem   tools\vsenv.bat call tools\android_build.bat [Release|RelWithDebInfo]
rem Output: out\build\android-arm64\*.so
cd /d %~dp0..
if not defined KFP_NDK set "KFP_NDK=D:\Claude\android-toolchain\sdk\ndk\30.0.16248370"
rem Set KFP_SKIP_PATCHES=1 while testing local SDK edits on top of the patches.
if not defined KFP_SKIP_PATCHES for %%P in (patches\rexglue-sdk\*.patch) do (
  git -C thirdparty\rexglue-sdk apply --reverse --check "%CD%\%%P" >nul 2>&1 || (
    echo applying %%P
    git -C thirdparty\rexglue-sdk apply --whitespace=nowarn "%CD%\%%P" || exit /b 1
  )
)
set CFG=%1
if "%CFG%"=="" set CFG=Release
if not exist out\build\android-arm64\build.ninja (
  cmake -S . -B out\build\android-arm64 -G Ninja ^
    -DCMAKE_TOOLCHAIN_FILE=%KFP_NDK%\build\cmake\android.toolchain.cmake ^
    -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-33 -DANDROID_STL=c++_shared ^
    -DCMAKE_BUILD_TYPE=%CFG% -DREXSDK_DIR=%CD%\thirdparty\rexglue-sdk ^
    -DREXGLUE_BUILD_TESTS=OFF -DREXGLUE_ENABLE_TRACY=OFF ^
    -DREXGLUE_CODEGEN_TOOL=%CD%\thirdparty\rexglue-sdk\out\win-amd64\Release\rexglue.exe ^
    -DCMAKE_C_FLAGS=-march=armv8.2-a -DCMAKE_CXX_FLAGS=-march=armv8.2-a || exit /b 1
)
cmake --build out\build\android-arm64
