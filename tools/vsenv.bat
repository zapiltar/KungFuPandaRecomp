@echo off
rem Runs a command inside the Visual Studio x64 build environment (MSVC headers/libs,
rem Windows SDK) with llvm-mingw's clang first on PATH. Used to build ReXGlue, which
rem needs Clang targeting the MSVC ABI.
rem   tools\vsenv.bat <command> [args...]
if not defined KFP_VS set "KFP_VS=C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools"
if not defined KFP_LLVM set "KFP_LLVM=D:\Claude\tools\llvm-mingw-20261104-ucrt-x86_64\bin"
call "%KFP_VS%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
set "PATH=%KFP_VS%\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin;%KFP_VS%\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja;%PATH%"
%*
