include("${CMAKE_CURRENT_LIST_DIR}/fetch.cmake")

# --- SDL. Only video and events are needed; audio is played by mpv / miniaudio.
foreach(sub AUDIO GPU RENDER CAMERA JOYSTICK HAPTIC HIDAPI POWER SENSOR TRAY VULKAN OFFSCREEN)
  set(SDL_${sub} OFF CACHE BOOL "" FORCE)
endforeach()
set(SDL_SHARED OFF CACHE BOOL "" FORCE)
set(SDL_STATIC ON CACHE BOOL "" FORCE)
set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
ps_fetch(SDL_DIR sdl3)
add_subdirectory("${SDL_DIR}" "${CMAKE_BINARY_DIR}/sdl3" EXCLUDE_FROM_ALL SYSTEM)

# --- Dear ImGui
ps_fetch(IMGUI_DIR imgui)
add_library(imgui STATIC
  ${IMGUI_DIR}/imgui.cpp
  ${IMGUI_DIR}/imgui_draw.cpp
  ${IMGUI_DIR}/imgui_tables.cpp
  ${IMGUI_DIR}/imgui_widgets.cpp
  ${IMGUI_DIR}/backends/imgui_impl_sdl3.cpp
  ${IMGUI_DIR}/backends/imgui_impl_opengl3.cpp)
target_include_directories(imgui SYSTEM PUBLIC ${IMGUI_DIR} ${IMGUI_DIR}/backends)
target_compile_definitions(imgui PUBLIC IMGUI_DISABLE_OBSOLETE_FUNCTIONS)
target_link_libraries(imgui PUBLIC SDL3::SDL3-static)

# --- FFmpeg for the editor and export. The DLLs are delay-loaded: watching a video must not wait for them.
add_library(ffmpeg INTERFACE)
if(WIN32)
  ps_fetch(FFMPEG_DIR ffmpeg)
  target_include_directories(ffmpeg SYSTEM INTERFACE ${FFMPEG_DIR}/include)
  target_link_directories(ffmpeg INTERFACE ${FFMPEG_DIR}/lib)
  target_link_libraries(ffmpeg INTERFACE avformat avcodec swresample swscale avutil delayimp)
  file(GLOB FFMPEG_DLLS "${FFMPEG_DIR}/bin/avformat-*.dll" "${FFMPEG_DIR}/bin/avcodec-*.dll"
    "${FFMPEG_DIR}/bin/avutil-*.dll" "${FFMPEG_DIR}/bin/swresample-*.dll" "${FFMPEG_DIR}/bin/swscale-*.dll")
  foreach(dll ${FFMPEG_DLLS})
    get_filename_component(dll_name "${dll}" NAME)
    target_link_options(ffmpeg INTERFACE "/DELAYLOAD:${dll_name}")
  endforeach()
endif()

# --- miniaudio: sound output of the editor
ps_fetch(MINIAUDIO_DIR miniaudio)
add_library(miniaudio INTERFACE)
target_include_directories(miniaudio SYSTEM INTERFACE ${MINIAUDIO_DIR})

# --- libmpv is loaded at run time, only headers are needed to build.
add_library(mpv_headers INTERFACE)
if(WIN32)
  ps_fetch(MPV_DIR mpv)
  target_include_directories(mpv_headers SYSTEM INTERFACE ${MPV_DIR}/include)
  set(MPV_DLL "${MPV_DIR}/libmpv-2.dll")
else()
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(MPV REQUIRED mpv)
  target_include_directories(mpv_headers SYSTEM INTERFACE ${MPV_INCLUDE_DIRS})
endif()
