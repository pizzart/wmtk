# zstd 1.6.0 vendored as the upstream single-file amalgamation
# (build/single_file_libs/create_single_file_library.sh output, zstd.c
# 2.3MB) with the stock lib/zstd.h alongside. Only compression is used
# (wmtk trace writer); the decompress half is linked but unused
enable_language(C) # root project is CXX-only; archive vars need C enabled
add_library(zstd STATIC zstd.c)
target_include_directories(zstd PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
set_target_properties(zstd PROPERTIES SYSTEM TRUE POSITION_INDEPENDENT_CODE ON)
target_compile_options(zstd PRIVATE -g0)
