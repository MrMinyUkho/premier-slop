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

# --- libmpv is loaded at run time, only headers are needed to build.
add_library(mpv_headers INTERFACE)
if(WIN32)
  ps_fetch(MPV_DIR mpv)
  target_include_directories(mpv_headers SYSTEM INTERFACE ${MPV_DIR}/include)
  set(MPV_DLL "${MPV_DIR}/libmpv-2.dll")
  # Stage 1 only uses ffmpeg.exe to generate test clips.
  ps_fetch(FFMPEG_DIR ffmpeg)
else()
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(MPV REQUIRED mpv)
  target_include_directories(mpv_headers SYSTEM INTERFACE ${MPV_INCLUDE_DIRS})
endif()
