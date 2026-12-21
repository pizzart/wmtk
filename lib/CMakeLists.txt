# DXSDK interface target: supplies the bundled d3d9/d3dx9 headers.
# The headers that come with DXSDK don't work with modern Windows SDKs
# https://stackoverflow.com/questions/66032294/directx-cmake-includes-break-windows-h
add_library(DXSDK INTERFACE)
target_include_directories(DXSDK INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/d3d9_headers")
set_target_properties(DXSDK PROPERTIES SYSTEM TRUE)

# backward-cpp: vendored single-header stack trace printer
add_library(backward INTERFACE)
target_include_directories(backward INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/backward")
set_target_properties(backward PROPERTIES SYSTEM TRUE)

# ImGui
add_subdirectory(imgui EXCLUDE_FROM_ALL SYSTEM)

# sol2
add_subdirectory(sol2 EXCLUDE_FROM_ALL SYSTEM)

# LuaJIT (upstream, built via its Makefile as a static lib; no CMake in tree)
option(LUAJIT_DISABLE_SSE2 "Build x86 LuaJIT without SSE2" OFF)
set(LUAJIT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/LuaJIT")
set(LUAJIT_SRC_DIR "${LUAJIT_DIR}/src")

# Derive the cross prefix from the CMake compiler (e.g.
# /usr/bin/i686-w64-mingw32-g++ -> i686-w64-mingw32-). LuaJIT's Makefile
# prepends CROSS to CC/AR/strip and keeps HOST_CC for host tools.
get_filename_component(_luajit_cxx_name "${CMAKE_CXX_COMPILER}" NAME)
if(_luajit_cxx_name MATCHES "^(.+)-g\\+\\+$")
  set(_luajit_mingw TRUE)
  set(LUAJIT_CROSS "${CMAKE_MATCH_1}-")
else()
  set(_luajit_mingw FALSE)
  set(LUAJIT_CROSS "")
endif()

if(_luajit_mingw OR NOT CMAKE_SYSTEM_NAME STREQUAL "Windows")
  set(LUAJIT_LIB "${LUAJIT_SRC_DIR}/libluajit.a")
  find_program(GMAKE_EXECUTABLE NAMES gmake make REQUIRED)

  set(LUAJIT_MAKE_ARGS
    BUILDMODE=static
    CROSS=${LUAJIT_CROSS}
  )
  # buildvm must match the target pointer size (32-bit Windows target here)
  if(CMAKE_SIZEOF_VOID_P EQUAL 4)
    list(APPEND LUAJIT_MAKE_ARGS "HOST_CC=gcc -m32")
  else()
    list(APPEND LUAJIT_MAKE_ARGS HOST_CC=gcc)
  endif()
  if(CMAKE_SYSTEM_NAME STREQUAL "Windows")
    list(APPEND LUAJIT_MAKE_ARGS TARGET_SYS=Windows)
  endif()
  if(LUAJIT_DISABLE_SSE2)
    list(APPEND LUAJIT_MAKE_ARGS "TARGET_CFLAGS=-mno-sse2 -mfpmath=387")
  endif()

  add_custom_command(
    OUTPUT "${LUAJIT_LIB}"
    COMMAND "${GMAKE_EXECUTABLE}" -C "${LUAJIT_SRC_DIR}" ${LUAJIT_MAKE_ARGS} libluajit.a
    VERBATIM
    USES_TERMINAL)
else()
  # Native Windows MSVC/clang-cl build: use LuaJIT's msvcbuild.bat static
  # target (requires a vcvarsall environment, i.e. cl.exe on PATH).
  set(LUAJIT_LIB "${LUAJIT_SRC_DIR}/lua51.lib")
  add_custom_command(
    OUTPUT "${LUAJIT_LIB}"
    COMMAND cmd /c "${LUAJIT_SRC_DIR}/msvcbuild.bat" static
    WORKING_DIRECTORY "${LUAJIT_SRC_DIR}"
    VERBATIM
    USES_TERMINAL)
endif()

add_custom_target(luajit_make ALL DEPENDS "${LUAJIT_LIB}")

add_library(libluajit INTERFACE)
add_dependencies(libluajit luajit_make)
target_include_directories(libluajit SYSTEM INTERFACE "${LUAJIT_SRC_DIR}")
target_link_libraries(libluajit INTERFACE "${LUAJIT_LIB}")

# zstd (vendored single-file amalgamation, see zstd/CMakeLists.txt)
add_subdirectory(zstd EXCLUDE_FROM_ALL SYSTEM)

# spdlog
set(SPDLOG_WCHAR_TO_UTF8_SUPPORT ON CACHE BOOL "" FORCE)
add_subdirectory(spdlog EXCLUDE_FROM_ALL SYSTEM)
