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

# LuaJIT
add_subdirectory(LuaJIT EXCLUDE_FROM_ALL SYSTEM)

# zstd (vendored single-file amalgamation, see zstd/CMakeLists.txt)
add_subdirectory(zstd EXCLUDE_FROM_ALL SYSTEM)

# spdlog
set(SPDLOG_WCHAR_TO_UTF8_SUPPORT ON CACHE BOOL "" FORCE)
add_subdirectory(spdlog EXCLUDE_FROM_ALL SYSTEM)
