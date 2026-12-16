# kfp - ReXGlue Recompiled Project
#
# The SDK package provides rexglue_project and the rexglue_setup_* functions.

cmake_minimum_required(VERSION 3.25)
project(kfp LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Custom Adreno drivers (Turnip) on Android, loaded with libadrenotools.
if (ANDROID)
  set(REXGLUE_ADRENOTOOLS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/libadrenotools")
endif ()

# Custom Adreno drivers (Turnip) on Android, loaded with libadrenotools.
if (ANDROID)
  set(REXGLUE_ADRENOTOOLS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/libadrenotools")
endif ()

if (REXSDK_DIR)
  add_subdirectory("${REXSDK_DIR}" rexglue-sdk)
else ()
  find_package(rexglue 0.15.0 REQUIRED CONFIG)
endif ()
rexglue_project(kfp OUTPUT_DIR generated/default)

# Host sources. src/main.cpp stays on the executable.
set(KFP_HOST_SOURCES src/kfp_hooks.cpp src/kfp_menu.cpp src/kfp_native.cpp)

# OBJECT and never STATIC, an archive drops the REX_EXPORT symbols.
add_library(kfp_common OBJECT ${KFP_HOST_SOURCES})
rexglue_setup_host_library(kfp_common)

if (WIN32)
  add_executable(kfp WIN32 src/main.cpp)
elseif (ANDROID)
  # SDLActivity loads libkfp.so and calls its SDL_main (see REX_DETAIL_ENTRY_POINTS).
  add_library(kfp SHARED src/main.cpp)
else ()
  add_executable(kfp src/main.cpp)
endif ()

rexglue_setup_target(kfp)
target_link_libraries(kfp PRIVATE kfp_common)
