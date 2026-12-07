# Third-party code fetched at configure time with pinned SHA-256 hashes. Later configures reuse the cached sources.
# Only the codec/hooking sources are compiled; upstream tools, tests and install rules are skipped.
include(FetchContent)

# zlib 1.3.1 (zlib license)
set(ZLIB_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
FetchContent_Declare(zlib
  URL https://zlib.net/fossils/zlib-1.3.1.tar.gz
  URL_HASH SHA256=9a93b2b7dfdac77ceba5a558a580e74667dd6fede4585b91eefb60f03b72df23)
FetchContent_MakeAvailable(zlib)
set_target_properties(zlib PROPERTIES EXCLUDE_FROM_ALL TRUE)

# Zopfli 1.0.3, miniz 2.2.0 and MinHook 1.3.4: SOURCE_SUBDIR points at a missing folder so that FetchContent only
# downloads them; the static libraries below are defined here.
FetchContent_Declare(zopfli
  URL https://github.com/google/zopfli/archive/refs/tags/zopfli-1.0.3.tar.gz
  URL_HASH SHA256=e955a7739f71af37ef3349c4fa141c648e8775bceb2195be07e86f8e638814bd
  SOURCE_SUBDIR sandloader-no-subproject)
FetchContent_Declare(miniz
  URL https://github.com/richgel999/miniz/archive/refs/tags/2.2.0.tar.gz
  URL_HASH SHA256=bd1136d0a1554520dcb527a239655777148d90fd2d51cf02c36540afc552e6ec
  SOURCE_SUBDIR sandloader-no-subproject)
FetchContent_Declare(minhook
  URL https://codeload.github.com/TsudaKageyu/minhook/tar.gz/refs/tags/v1.3.4
  URL_HASH SHA256=1aebeae4ca898330c507860acc2fca2eb335fe446a3a2b8444c3bf8b2660a14e
  SOURCE_SUBDIR sandloader-no-subproject)
FetchContent_MakeAvailable(zopfli miniz minhook)

add_library(sandloader_minhook STATIC
  ${minhook_SOURCE_DIR}/src/buffer.c ${minhook_SOURCE_DIR}/src/hook.c
  ${minhook_SOURCE_DIR}/src/trampoline.c ${minhook_SOURCE_DIR}/src/hde/hde64.c)
target_include_directories(sandloader_minhook PUBLIC ${minhook_SOURCE_DIR}/include)

set(zopfli_sources blocksplitter cache deflate hash katajainen lz77 squeeze tree util)
list(TRANSFORM zopfli_sources PREPEND ${zopfli_SOURCE_DIR}/src/zopfli/)
list(TRANSFORM zopfli_sources APPEND .c)
add_library(sandloader_zopfli STATIC ${zopfli_sources})
target_include_directories(sandloader_zopfli PUBLIC ${zopfli_SOURCE_DIR}/src)

add_library(sandloader_miniz STATIC ${miniz_SOURCE_DIR}/miniz.c ${miniz_SOURCE_DIR}/miniz_tdef.c)
include(GenerateExportHeader)
generate_export_header(sandloader_miniz BASE_NAME miniz EXPORT_FILE_NAME ${miniz_BINARY_DIR}/miniz_export.h)
target_include_directories(sandloader_miniz PUBLIC ${miniz_SOURCE_DIR} ${miniz_BINARY_DIR})
target_compile_definitions(sandloader_miniz PUBLIC MINIZ_NO_ARCHIVE_APIS MINIZ_NO_ZLIB_APIS MINIZ_NO_ZLIB_COMPATIBLE_NAMES)

# nlohmann/json 3.12.0 (MIT) is vendored in third_party/nlohmann.
add_library(sandloader_json INTERFACE)
target_include_directories(sandloader_json INTERFACE ${PROJECT_SOURCE_DIR}/third_party)

# License texts that must ship beside redistributed builds: <target dir>/licenses/<name>.txt
set(SANDLOADER_THIRD_PARTY_LICENSES
  "${PROJECT_SOURCE_DIR}/third_party/nlohmann/LICENSE.MIT=nlohmann-json"
  "${minhook_SOURCE_DIR}/LICENSE.txt=minhook"
  "${zopfli_SOURCE_DIR}/COPYING=zopfli"
  "${miniz_SOURCE_DIR}/LICENSE=miniz"
  "${zlib_SOURCE_DIR}/README=zlib")
