cmake_minimum_required(VERSION 3.28)
project(premier-slop VERSION 1.1.0 LANGUAGES C CXX RC)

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
target_link_libraries(ps_core PUBLIC ps_options PRIVATE shlwapi shell32 advapi32 ole32 dxgi)

add_library(ps_edit_model STATIC src/editor/project.cpp src/editor/mixer.cpp)
target_link_libraries(ps_edit_model PUBLIC ps_options)

add_library(miniaudio_impl STATIC src/editor/miniaudio_impl.cpp)
target_link_libraries(miniaudio_impl PUBLIC miniaudio)

add_library(ps_editor STATIC
  src/editor/video_decoder.cpp
  src/editor/video_source.cpp
  src/editor/audio_store.cpp
  src/editor/audio_output.cpp
  src/editor/editor.cpp)
target_link_libraries(ps_editor PUBLIC ps_core ps_edit_model ffmpeg PRIVATE miniaudio_impl)

add_library(ps_export STATIC src/export/encoders.cpp src/export/exporter.cpp)
target_link_libraries(ps_export PUBLIC ps_editor)

add_library(ps_render STATIC
  src/render/gl.cpp
  src/render/picture.cpp
  src/render/renderer.cpp
  src/render/export_renderer.cpp)
target_link_libraries(ps_render PUBLIC ps_core ps_edit_model ffmpeg SDL3::SDL3-static opengl32)

configure_file(src/app/app.rc.in app.rc @ONLY)
set_source_files_properties("${CMAKE_CURRENT_BINARY_DIR}/app.rc" PROPERTIES
  OBJECT_DEPENDS "${CMAKE_SOURCE_DIR}/assets/premier-slop.ico")
add_executable(premier-slop WIN32
  "${CMAKE_CURRENT_BINARY_DIR}/app.rc"
  src/app/main.cpp
  src/app/app.cpp
  src/app/bench.cpp
  src/ui/player_ui.cpp
  src/ui/editor_ui.cpp
  src/ui/mask_ui.cpp
  src/app/editor_mode.cpp
  src/viewer/mpv_api.cpp
  src/viewer/viewer.cpp)
target_link_libraries(premier-slop PRIVATE ps_core ps_export ps_render imgui mpv_headers)
add_custom_command(TARGET premier-slop POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different "${MPV_DLL}" ${FFMPEG_DLLS} "$<TARGET_FILE_DIR:premier-slop>"
  VERBATIM)

enable_testing()
add_executable(ps_tests tests/tests.cpp)
target_link_libraries(ps_tests PRIVATE ps_core advapi32)
add_test(NAME ps_tests COMMAND ps_tests)

add_executable(ps_ui_tests tests/ui_tests.cpp src/ui/player_ui.cpp src/ui/editor_ui.cpp src/ui/mask_ui.cpp)
target_link_libraries(ps_ui_tests PRIVATE ps_core ps_edit_model imgui)
add_test(NAME ps_ui_tests COMMAND ps_ui_tests)

add_executable(ps_project_tests tests/project_tests.cpp)
target_link_libraries(ps_project_tests PRIVATE ps_edit_model)
add_test(NAME ps_project_tests COMMAND ps_project_tests)

# Needs the clips from scripts/make-test-clips.ps1. Split so that ctest -j can run the parts together.
if(EXISTS "${CMAKE_SOURCE_DIR}/testdata/clip1_multitrack.mp4")
  add_executable(ps_media_tests tests/media_tests.cpp)
  target_link_libraries(ps_media_tests PRIVATE ps_editor)
  foreach(part audio h264 other)
    add_test(NAME ps_media_${part} COMMAND ps_media_tests "${CMAKE_SOURCE_DIR}/testdata" ${part})
  endforeach()
  add_executable(ps_export_tests tests/export_tests.cpp)
  target_link_libraries(ps_export_tests PRIVATE ps_export)
  # Masks need OpenGL, but no visible window.
  add_executable(ps_mask_tests tests/mask_tests.cpp)
  target_link_libraries(ps_mask_tests PRIVATE ps_export ps_render)
  foreach(part gpu export)
    add_test(NAME ps_mask_${part} COMMAND ps_mask_tests "${CMAKE_SOURCE_DIR}/testdata" ${part})
  endforeach()
  foreach(part encoders sources copy audio behaviour)
    add_test(NAME ps_export_${part} COMMAND ps_export_tests "${CMAKE_SOURCE_DIR}/testdata" ${part})
  endforeach()
endif()
