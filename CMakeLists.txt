cmake_minimum_required(VERSION 3.20)
project(AlbionReforged VERSION 0.1.0 DESCRIPTION "Albion Reforged - Vulkan, 4K and controller overhaul for Fable: The Lost Chapters" LANGUAGES C CXX)

# 32-bit Windows DLL. Build with the i686 mingw-w64 toolchain file:
#   cmake -B build -G Ninja -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-i686.cmake -DCMAKE_BUILD_TYPE=Release
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
  message(FATAL_ERROR "Fable.exe is 32-bit: configure with an i686 toolchain")
endif()

# zlib-ng (zlib licence) in zlib-compatible mode: replaces Fable's zlib 1.2.1 inflate
# (see src/compatibility/fast_inflate.cpp). Static, no gz file functions, no tests.
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(ZLIB_COMPAT ON CACHE BOOL "" FORCE)
set(WITH_GZFILEOP OFF CACHE BOOL "" FORCE)
set(ZLIB_ENABLE_TESTS OFF CACHE BOOL "" FORCE)
set(ZLIBNG_ENABLE_TESTS OFF CACHE BOOL "" FORCE)
set(WITH_GTEST OFF CACHE BOOL "" FORCE)
set(ZLIB_SYMBOL_PREFIX "fve_" CACHE STRING "" FORCE)
# Uses a local checkout in third_party/zlib-ng when there is one, otherwise downloads the pinned
# release from GitHub at configure time (so the repository does not carry zlib-ng's sources).
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/zlib-ng/CMakeLists.txt")
  add_subdirectory(third_party/zlib-ng EXCLUDE_FROM_ALL)
else()
  include(FetchContent)
  FetchContent_Declare(zlibng
    GIT_REPOSITORY https://github.com/zlib-ng/zlib-ng.git
    GIT_TAG 12731092979c6d07f42da27da673a9f6c7b13586   # 2.3.3
    GIT_SHALLOW FALSE)
  FetchContent_GetProperties(zlibng)
  if(NOT zlibng_POPULATED)
    FetchContent_Populate(zlibng)
  endif()
  add_subdirectory(${zlibng_SOURCE_DIR} ${zlibng_BINARY_DIR} EXCLUDE_FROM_ALL)
endif()
# Called from game code, which only guarantees 4-byte stack alignment: realign for SSE/AVX.
target_compile_options(zlib-ng PRIVATE -mstackrealign)

file(GLOB_RECURSE FVE_SOURCES CONFIGURE_DEPENDS src/*.cpp)
add_library(d3d9 SHARED ${FVE_SOURCES} src/d3d9_proxy/d3d9.def)
set_target_properties(d3d9 PROPERTIES PREFIX "" OUTPUT_NAME "d3d9")
target_include_directories(d3d9 PRIVATE src)
target_compile_definitions(d3d9 PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0601
                           FVE_VERSION="${PROJECT_VERSION}")
# SSE maths: D3D9/DXVK put the x87 unit in 24-bit precision (no FPU_PRESERVE), which would
# wreck double-precision timing maths if we used x87.
target_compile_options(d3d9 PRIVATE -msse2 -mfpmath=sse -Wall -Wno-unknown-pragmas -fno-strict-aliasing)
target_link_options(d3d9 PRIVATE -static -static-libgcc -static-libstdc++ -Wl,--enable-stdcall-fixup
                    -Wl,--kill-at)
target_link_libraries(d3d9 PRIVATE zlib-ng winmm user32 kernel32 uuid dxguid hid setupapi)
