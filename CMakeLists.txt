cmake_minimum_required(VERSION 3.24)
project(SandLoader VERSION 0.1.0 DESCRIPTION "Mod loader ASI for GTA V" LANGUAGES C CXX RC)

if(NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(FATAL_ERROR "SandLoader requires 64-bit Windows")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# Codecs and the MSVC runtime are linked statically: SandLoader.asi needs no runtime DLLs.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
# SandLoader.asi, SandLoaderCheck.exe and the tests land in build/<config>/ (build.ps1 and package.ps1 rely on it).
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}")

list(APPEND CMAKE_MODULE_PATH "${PROJECT_SOURCE_DIR}/cmake")
include(Dependencies)
include(EmbedFile)

# Encoded NG material, embedded when present (it ships in src/data). A build without it still works; NG tables are then
# supplied at runtime through SandLoader.keys/ng-decrypt.bin (docs/crypto.md).
set(SANDLOADER_NG_MATERIAL "${PROJECT_SOURCE_DIR}/src/data/ng-material.bin" CACHE FILEPATH
  "Encoded NG material to embed into SandLoader (optional)")

add_subdirectory(src)

include(CTest)
if(BUILD_TESTING)
  add_subdirectory(tests)
endif()
