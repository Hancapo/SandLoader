# Common compile settings for every SandLoader target (libraries, ASI, tools and tests).
add_library(sandloader_options INTERFACE)
target_compile_definitions(sandloader_options INTERFACE
  WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE SANDLOADER_VERSION="${PROJECT_VERSION}")
target_compile_options(sandloader_options INTERFACE /W4 /permissive- /utf-8)
# Internal headers are included relative to src/ ("core/native_ui.hpp", "game/native_work.hpp").
target_include_directories(sandloader_options INTERFACE ${CMAKE_CURRENT_SOURCE_DIR})

set(generated_dir "${CMAKE_CURRENT_BINARY_DIR}/generated")
# config/SandLoader.ini is also the default INI the loader writes when none exists.
sandloader_embed_file("${PROJECT_SOURCE_DIR}/config/SandLoader.ini" "${generated_dir}/default_ini.inc")

# ---- sandloader_core: discovery, RPF/crypto, caches, settings and map data. Unit-testable, no game hooks.
add_library(sandloader_core STATIC
  core/build_cache.cpp
  core/cache.cpp
  core/compression.cpp
  core/convert.cpp
  core/crypto.cpp
  core/crypto_discovery.cpp
  core/file_identity.cpp
  core/live_change_sets.cpp
  core/live_cleanup.cpp
  core/live_interiors.cpp
  core/loader.cpp
  core/loose_dlc.cpp
  core/loose_dlc_rebuild.cpp
  core/loose_dlc_writer.cpp
  core/map_data.cpp
  core/mod_packages.cpp
  core/native_ui.cpp
  core/package_state.cpp
  core/rpf.cpp
  core/rpf_build.cpp
  core/rpf_package.cpp
  core/rpf_patch.cpp
  core/rpf_prepare.cpp
  core/settings.cpp
  core/visual_settings.cpp)
target_include_directories(sandloader_core PUBLIC ${PROJECT_SOURCE_DIR}/include PRIVATE ${generated_dir})
target_link_libraries(sandloader_core
  PUBLIC sandloader_options
  PRIVATE sandloader_json zlibstatic sandloader_zopfli sandloader_miniz bcrypt)
target_include_directories(sandloader_core PRIVATE ${zlib_SOURCE_DIR} ${zlib_BINARY_DIR})

if(EXISTS "${SANDLOADER_NG_MATERIAL}")
  file(SHA256 "${SANDLOADER_NG_MATERIAL}" ng_material_hash)
  if(NOT ng_material_hash STREQUAL "dc35981f822e892ced3aa81d31e7a96927d573ee28f67417592b5afeaf330832")
    message(FATAL_ERROR "SANDLOADER_NG_MATERIAL (${SANDLOADER_NG_MATERIAL}) does not match the expected SHA-256")
  endif()
  sandloader_embed_file("${SANDLOADER_NG_MATERIAL}" "${generated_dir}/ng_material.inc")
  target_compile_definitions(sandloader_core PRIVATE SANDLOADER_EMBEDDED_NG_MATERIAL=1)
  message(STATUS "SandLoader: embedding NG material from ${SANDLOADER_NG_MATERIAL}")
else()
  message(STATUS "SandLoader: no NG material embedded; NG tables come from SandLoader.keys at runtime")
endif()

# ---- sandloader_game: native game-side integration (hooks, streaming, live switching).
add_library(sandloader_game STATIC
  game/live_files.cpp
  game/native_archetypes.cpp
  game/native_archive.cpp
  game/native_change_sets.cpp
  game/native_cloud_archive.cpp
  game/native_clouds.cpp
  game/native_interiors.cpp
  game/native_map_capability.cpp
  game/native_map_data.cpp
  game/native_map_switch.cpp
  game/native_map_transaction.cpp
  game/native_map_types.cpp
  game/native_modifiers.cpp
  game/native_mounts.cpp
  game/native_package_files.cpp
  game/native_package_runtime.cpp
  game/native_settings.cpp
  game/native_settings_clouds.cpp
  game/native_settings_objects.cpp
  game/native_settings_timecycle.cpp
  game/native_settings_weather.cpp
  game/native_settings_batch.cpp
  game/native_streaming.cpp
  game/native_visual_transaction.cpp
  game/native_work.cpp)
target_link_libraries(sandloader_game PUBLIC sandloader_core sandloader_minhook PRIVATE sandloader_json)

# ---- sandloader_runtime: loader start-up and in-game UI. Everything of the ASI but its DllMain.
add_library(sandloader_runtime STATIC
  runtime/live_visual.cpp
  runtime/loading_ui.cpp
  runtime/mods_image.cpp
  runtime/mods_menu.cpp
  runtime/mods_ui.cpp
  runtime/windows_loader.cpp
  runtime/windows_loader_hooks.cpp
  runtime/windows_loader_worker.cpp)
target_link_libraries(sandloader_runtime PUBLIC sandloader_game windowscodecs ole32)

# ---- SandLoader.asi
configure_file(runtime/version.rc.in "${generated_dir}/SandLoader.rc" @ONLY)
add_library(SandLoader SHARED runtime/entrypoint.cpp "${generated_dir}/SandLoader.rc")
target_link_libraries(SandLoader PRIVATE sandloader_runtime)
set_target_properties(SandLoader PROPERTIES PREFIX "" SUFFIX ".asi")

set(license_copies "")
foreach(entry IN LISTS SANDLOADER_THIRD_PARTY_LICENSES)
  string(REPLACE "=" ";" entry "${entry}")
  list(GET entry 0 license_source)
  list(GET entry 1 license_name)
  list(APPEND license_copies COMMAND ${CMAKE_COMMAND} -E copy_if_different "${license_source}"
    "$<TARGET_FILE_DIR:SandLoader>/licenses/${license_name}.txt")
endforeach()
add_custom_command(TARGET SandLoader POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different "${PROJECT_SOURCE_DIR}/config/SandLoader.ini" "$<TARGET_FILE_DIR:SandLoader>/SandLoader.ini"
  COMMAND ${CMAKE_COMMAND} -E copy_if_different "${PROJECT_SOURCE_DIR}/config/mod.example.json" "$<TARGET_FILE_DIR:SandLoader>/mod.example.json"
  COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:SandLoader>/licenses"
  COMMAND ${CMAKE_COMMAND} -E copy_if_different "${PROJECT_SOURCE_DIR}/LICENSE" "$<TARGET_FILE_DIR:SandLoader>/licenses/sandloader.txt"
  ${license_copies})

# ---- SandLoaderCheck.exe: discovery/conflict/INI report without loading into the game (docs/packaging.md).
add_executable(SandLoaderCheck
  tools/check_tool.cpp
  tools/check_tool_checks.cpp
  tools/check_tool_report.cpp)
target_link_libraries(SandLoaderCheck PRIVATE sandloader_core sandloader_json version)
