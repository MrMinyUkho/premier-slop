# Prepares a fresh checkout on any OS: cmake -P bootstrap.cmake
# On Windows run bootstrap.ps1 instead: it finds MSVC and then calls this file.
#   -DPRESET=debug   preset to configure (default: release)
#   -DFETCH_ONLY=ON  only download and unpack dependencies
cmake_minimum_required(VERSION 3.28)
include("${CMAKE_CURRENT_LIST_DIR}/cmake/fetch.cmake")
if(NOT DEFINED PRESET)
  set(PRESET release)
endif()

find_program(NINJA ninja)
if(NOT NINJA)
  message(FATAL_ERROR "ninja not found. Windows: winget install Ninja-build.Ninja; Debian: apt install ninja-build")
endif()

ps_fetch(_ sdl3)
ps_fetch(_ imgui)
ps_fetch(_ miniaudio)
if(CMAKE_HOST_WIN32)
  ps_fetch(_ mpv)
  ps_fetch(_ ffmpeg)
else()
  find_program(PKG_CONFIG pkg-config)
  if(PKG_CONFIG)
    execute_process(COMMAND "${PKG_CONFIG}" --exists mpv RESULT_VARIABLE missing)
  endif()
  if(NOT PKG_CONFIG OR missing)
    message(FATAL_ERROR "libmpv not found. Debian: apt install pkg-config libmpv-dev ffmpeg; Arch: pacman -S mpv ffmpeg")
  endif()
endif()

if(NOT FETCH_ONLY)
  execute_process(COMMAND "${CMAKE_COMMAND}" --preset "${PRESET}"
    WORKING_DIRECTORY "${CMAKE_CURRENT_LIST_DIR}" COMMAND_ERROR_IS_FATAL ANY)
endif()
message(STATUS "Ready.")
