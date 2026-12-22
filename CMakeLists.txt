cmake_minimum_required(VERSION 3.28)
project(premier-slop VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
# Static CRT: the program must start on a machine without the VC++ redistributable.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

if(NOT WIN32)
  message(FATAL_ERROR "Only Windows is supported so far: src/platform has no implementation for ${CMAKE_SYSTEM_NAME}.")
endif()

include(cmake/dependencies.cmake)

add_library(ps_options INTERFACE)
target_include_directories(ps_options INTERFACE src)
if(MSVC)
  target_compile_options(ps_options INTERFACE /W4 /utf-8 /permissive- /EHsc)
  target_compile_definitions(ps_options INTERFACE NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
else()
  target_compile_options(ps_options INTERFACE -Wall -Wextra)
endif()

# Everything that works without a window. Tests link only this.
add_library(ps_core STATIC
  src/app/log.cpp
  src/app/settings.cpp
  src/viewer/audio_graph.cpp
  src/viewer/folder_list.cpp
  src/platform/platform_win.cpp)
target_link_libraries(ps_core PUBLIC ps_options PRIVATE shlwapi shell32 advapi32 ole32)

add_executable(premier-slop WIN32
  src/app/main.cpp
  src/app/app.cpp
  src/app/bench.cpp
  src/render/renderer.cpp
  src/ui/player_ui.cpp
  src/viewer/mpv_api.cpp
  src/viewer/viewer.cpp)
target_link_libraries(premier-slop PRIVATE ps_core imgui SDL3::SDL3-static mpv_headers opengl32)
add_custom_command(TARGET premier-slop POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different "${MPV_DLL}" "$<TARGET_FILE_DIR:premier-slop>"
  VERBATIM)

enable_testing()
add_executable(ps_tests tests/tests.cpp)
target_link_libraries(ps_tests PRIVATE ps_core advapi32)
add_test(NAME ps_tests COMMAND ps_tests)

add_executable(ps_ui_tests tests/ui_tests.cpp src/ui/player_ui.cpp)
target_link_libraries(ps_ui_tests PRIVATE ps_core imgui)
add_test(NAME ps_ui_tests COMMAND ps_ui_tests)
