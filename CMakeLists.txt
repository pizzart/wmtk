cmake_minimum_required(VERSION 3.25)

if(${CMAKE_SOURCE_DIR} STREQUAL ${CMAKE_BINARY_DIR})
  message(FATAL_ERROR "Prevented in-tree built. Please create a build directory outside of the wmtk source code and call cmake from there")
endif()

if (POLICY CMP0048)
  cmake_policy(SET CMP0048 NEW)
endif()

if (POLICY CMP0074)
  cmake_policy(SET CMP0074 NEW)
endif()

if (POLICY CMP0091)
	cmake_policy(SET CMP0091 NEW)
endif()

# Default toolchain: widberg LLVM (clang-cl/lld-link, i386-pc-win32-msvc).
# Pass -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-toolchain.cmake for a MinGW-w64
# cross-build from Linux instead.
if(NOT CMAKE_TOOLCHAIN_FILE)
  include(cmake/widberg-toolchain.cmake)
endif()

project(wmtk VERSION 0.1.0.0 LANGUAGES CXX)

set(CMAKE_BUILD_TYPE RelWithDebInfo) # Override build type for correct optimization flags
set(CMAKE_EXPORT_COMPILE_COMMANDS ON) # Generate compile_commands.json for clangd
set(CMAKE_INTERPROCEDURAL_OPTIMIZATION OFF) # Disable LTO
cmake_policy(SET CMP0091 NEW) # Enable MSVC runtime library selection
set(CMAKE_MSVC_RUNTIME_LIBRARY "") # Manually set runtime library to avoid warning

if(CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
  add_compile_options("/MT$<$<CONFIG:Debug>:d>" "$<$<COMPILE_LANGUAGE:CXX>:/GR>" "/GS-" "/clang:-ffast-math" "/clang:-fno-finite-math-only") # Use static runtime libraries
  add_link_options("/MANIFEST:NO") # Disable manifest generation
endif()

add_compile_definitions("_CRT_SECURE_NO_DEPRECATE" "_CRT_SECURE_NO_WARNINGS" "_WINSOCK_DEPRECATED_NO_WARNINGS") # Disable CRT/Winsock warnings

# Compile in SPDLOG_TRACE/DEBUG call sites (default active level is INFO,
# which compiles them out entirely - they could never reach the ringbuffer
# sink no matter what level is selected at runtime)
add_compile_definitions(SPDLOG_ACTIVE_LEVEL=SPDLOG_LEVEL_TRACE)

option(WMTK_DOCS        "Build the documentation." OFF)

set(CMAKE_CXX_STANDARD 23 CACHE INTERNAL "")
set(CMAKE_CXX_STANDARD_REQUIRED ON CACHE INTERNAL "")
if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
  add_compile_options("/clang:-fdebug-prefix-map=${PROJECT_SOURCE_DIR}=.")
endif()
set(CMAKE_MODULE_PATH ${CMAKE_MODULE_PATH} "${CMAKE_SOURCE_DIR}/cmake" CACHE INTERNAL "")

add_subdirectory(lib)

# The output DLL is named dinput8.dll: it is a proxy that forwards
# DirectInput8Create to the real System32 dinput8.dll, then installs the
# DX9/Lua hooks. Drop it next to WALL-E.exe.
add_library(wmtk SHARED
  src/wmtk.cpp
  src/console.cpp
  src/hooks/hooks.cpp
  src/hooks/d3d9.cpp
  src/hooks/dinput8.cpp
  src/lua/bind.cpp
  src/lua/bind_impl.cpp
  src/patch_asm.cpp
  src/mixin.cpp
  mods/patches_mixin.cpp
  src/trace.cpp
  src/lua/imgui_bind.cpp
  src/dinput8.def
)
set_target_properties(wmtk PROPERTIES OUTPUT_NAME "dinput8" PREFIX "")
target_include_directories(wmtk PRIVATE src include)
target_link_libraries(wmtk PUBLIC imgui spdlog libluajit sol2 DXSDK backward d3d9 dinput8 xinput dbghelp dwmapi zstd)

# Regenerate wmtk.d.lua (EmmyLua/LuaLS annotations) whenever the binding
# sources or the generator change.
find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
	add_custom_command(
		OUTPUT ${CMAKE_SOURCE_DIR}/wmtk.d.lua ${CMAKE_SOURCE_DIR}/src/lua/lua_signatures.h
		COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/gen_wmtk_d.py
			-o ${CMAKE_SOURCE_DIR}/wmtk.d.lua
		DEPENDS src/lua/bind.cpp src/patch_asm.cpp src/mixin.cpp src/lua/imgui_bind.cpp tools/gen_wmtk_d.py
			mods/coop.lua mods/dbg.lua mods/patches.lua
		COMMENT "Generating wmtk.d.lua (LuaLS annotations) + lua_signatures.h"
		VERBATIM)
	add_custom_target(wmtk_lua_ls ALL DEPENDS ${CMAKE_SOURCE_DIR}/wmtk.d.lua ${CMAKE_SOURCE_DIR}/src/lua/lua_signatures.h)
	# lua_signatures.h is included by wmtk.cpp - generate it before compiling
	add_dependencies(wmtk wmtk_lua_ls)

	# Regenerate src/tsc_commands.h + the tsc_commands.md table from
	# data/tsc_commands.csv (the source of truth) whenever the CSV or generator
	# changes. The header is compiled into the DLL, so build it first.
	add_custom_command(
		OUTPUT ${CMAKE_SOURCE_DIR}/src/tsc_commands.h ${CMAKE_SOURCE_DIR}/tsc_commands.md
		COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/gen_tsc_commands.py
		DEPENDS data/tsc_commands.csv tools/gen_tsc_commands.py
		COMMENT "Generating tsc_commands.h + tsc_commands.md table from data/tsc_commands.csv"
		VERBATIM)
	add_custom_target(wmtk_tsc_gen ALL DEPENDS ${CMAKE_SOURCE_DIR}/src/tsc_commands.h ${CMAKE_SOURCE_DIR}/tsc_commands.md)
	add_dependencies(wmtk wmtk_tsc_gen)
endif()

if(WMTK_DOCS)
	add_subdirectory(docs)
endif()
