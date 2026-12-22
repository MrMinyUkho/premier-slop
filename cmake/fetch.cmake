# Pinned third-party archives. Used both by bootstrap.cmake (script mode) and by the main build.
#   ps_fetch(<out_var> <name>)  downloads, checks SHA-256, unpacks once, returns the source directory.
get_filename_component(PS_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
set(PS_CACHE "${PS_ROOT}/third_party/cache")  # archives
set(PS_DEPS "${PS_ROOT}/third_party/deps")    # unpacked, shared by all presets

macro(ps_pin name file url sha256)
  set(PS_${name}_FILE "${file}")
  set(PS_${name}_URL "${url}")
  set(PS_${name}_SHA256 "${sha256}")
endmacro()

# SDL 3.4.22 (zlib)
ps_pin(sdl3 SDL3-3.4.22.zip
  https://github.com/libsdl-org/SDL/releases/download/release-3.4.22/SDL3-3.4.22.zip
  a1835e60125cce9a84ebc6f8cc45895b548d6d4303ff6a35567440b21d3d0fe8)
# Dear ImGui 1.93.1 (MIT)
ps_pin(imgui imgui-1.93.1.zip
  https://github.com/ocornut/imgui/archive/refs/tags/v1.93.1.zip
  46995be2b3185c6132491673635945b0b18b22a4d28f31ef0e6f331ac165a267)
# libmpv, client API 2.7, GPL build, Windows x64. shinchiro keeps releases for about two months:
# if the download fails, put the archive into third_party/cache by hand or move the pin.
ps_pin(mpv mpv-dev-x86_64-20261210-git-afd386480c.7z
  https://github.com/shinchiro/mpv-winbuild-cmake/releases/download/20261210/mpv-dev-x86_64-20261210-git-afd386480c.7z
  9f7cb0c52e4e1297aa5ab2e33fe59273b81646a8d93b9361042d8d4c875d3af5)
# FFmpeg 9.1, GPL shared build, Windows x64. A month-end build: those are kept much longer.
ps_pin(ffmpeg ffmpeg-n9.1-7-gb19b76de55-win64-gpl-shared-9.1.zip
  https://github.com/BtbN/FFmpeg-Builds/releases/download/autobuild-2026-11-30-12-45/ffmpeg-n9.1-7-gb19b76de55-win64-gpl-shared-9.1.zip
  65b78c3dd8e2885e1ac98f8ff39ae04fde4d88e9373fe30f24b87a4644ff3df4)

# miniaudio 0.11.26 (public domain / MIT-0), a single header
ps_pin(miniaudio miniaudio-0.11.26.h
  https://raw.githubusercontent.com/mackron/miniaudio/0.11.26/miniaudio.h
  6b376c7fbb1352ba1e0e432ab66069b335ea9405e45cb6c30b97ef0f3c9c3e0e)

function(ps_fetch out_var name)
  set(archive "${PS_CACHE}/${PS_${name}_FILE}")
  set(sha "${PS_${name}_SHA256}")
  string(SUBSTRING "${sha}" 0 12 short)
  set(dir "${PS_DEPS}/${name}-${short}")  # a new pin gets a new directory

  if(NOT EXISTS "${dir}")
    set(actual "")
    if(EXISTS "${archive}")
      file(SHA256 "${archive}" actual)
    endif()
    if(NOT actual STREQUAL sha)
      message(STATUS "${name}: downloading ${PS_${name}_URL}")
      file(MAKE_DIRECTORY "${PS_CACHE}")
      file(DOWNLOAD "${PS_${name}_URL}" "${archive}.part" STATUS status TLS_VERIFY ON INACTIVITY_TIMEOUT 60)
      list(GET status 0 code)
      if(NOT code EQUAL 0)
        file(REMOVE "${archive}.part")
        message(FATAL_ERROR "${name}: download failed: ${status}\nPut the file here by hand: ${archive}")
      endif()
      file(SHA256 "${archive}.part" actual)
      if(NOT actual STREQUAL sha)
        file(REMOVE "${archive}.part")
        message(FATAL_ERROR "${name}: SHA-256 mismatch\n  expected ${sha}\n  got      ${actual}")
      endif()
      file(RENAME "${archive}.part" "${archive}")
    endif()
    message(STATUS "${name}: unpacking")
    file(REMOVE_RECURSE "${dir}.tmp")
    file(MAKE_DIRECTORY "${dir}.tmp")
    if(archive MATCHES "\\.h$")
      file(COPY_FILE "${archive}" "${dir}.tmp/${name}.h")
    else()
      file(ARCHIVE_EXTRACT INPUT "${archive}" DESTINATION "${dir}.tmp")
    endif()
    file(RENAME "${dir}.tmp" "${dir}")
  endif()

  # Most archives have a single top-level directory.
  file(GLOB entries "${dir}/*")
  list(LENGTH entries count)
  if(count EQUAL 1 AND IS_DIRECTORY "${entries}")
    set(dir "${entries}")
  endif()
  message(STATUS "${name}: ${dir}")
  set(${out_var} "${dir}" PARENT_SCOPE)
endfunction()
