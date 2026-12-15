@echo off
rem tools\vsenv.bat call tools\rexsdk_build.bat <config> [targets...]
cd /d %~dp0..
set CFG=%1
shift
cmake --build build\rexsdk --config %CFG% --target %1 %2 %3 %4
