# Test executables. Many tests #include the .cpp file under test to reach its internal linkage helpers and link the
# library that provides the rest; the library copy of that object is then never pulled in by the linker.
#
# sandloader_test(<name>
#   [SOURCE <file>]          default: <name>_tests.cpp
#   [LIBS <targets...>]      default: sandloader_core
#   [ARGS <args...>]         command-line arguments of the test
#   [DEPENDS <targets...>]   targets the test runs (the ASI, fixtures)
#   [FIXTURE_DIR <dir>]      run the executable from ${CMAKE_BINARY_DIR}/<dir> (runtime tests load the ASI beside it)
#   [MODES <modes...>]       register one test per mode, named <name>_<mode>, with the mode as the last argument
#   [TIMEOUT <seconds>] [CRYPTO] [SERIAL])
# CRYPTO tests use the crypto fixtures that sandloader_crypto writes.
function(sandloader_test name)
  cmake_parse_arguments(T "CRYPTO;SERIAL" "SOURCE;FIXTURE_DIR;TIMEOUT" "LIBS;ARGS;DEPENDS;MODES" ${ARGN})
  if(NOT T_SOURCE)
    set(T_SOURCE ${name}_tests.cpp)
  endif()
  if(NOT T_LIBS)
    set(T_LIBS sandloader_core)
  endif()
  set(exe sandloader_${name}_tests)
  add_executable(${exe} ${T_SOURCE})
  target_link_libraries(${exe} PRIVATE ${T_LIBS})
  # Test code reuses names in nested scopes, narrows fixture bytes and calls plain CRT functions on purpose.
  target_compile_options(${exe} PRIVATE /wd4244 /wd4456 /wd4459 /wd4996)
  if(T_DEPENDS)
    add_dependencies(${exe} ${T_DEPENDS})
  endif()
  if(T_FIXTURE_DIR)
    set_target_properties(${exe} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/${T_FIXTURE_DIR}")
  endif()
  set(tests "")
  if(T_MODES)
    foreach(mode IN LISTS T_MODES)
      add_test(NAME sandloader_${name}_${mode} COMMAND ${exe} ${T_ARGS} ${mode})
      list(APPEND tests sandloader_${name}_${mode})
    endforeach()
  else()
    add_test(NAME sandloader_${name} COMMAND ${exe} ${T_ARGS})
    set(tests sandloader_${name})
  endif()
  foreach(test IN LISTS tests)
    if(T_TIMEOUT)
      set_tests_properties(${test} PROPERTIES TIMEOUT ${T_TIMEOUT})
    endif()
    if(T_CRYPTO)
      set_tests_properties(${test} PROPERTIES FIXTURES_REQUIRED crypto_material)
    endif()
    if(T_SERIAL)
      set_tests_properties(${test} PROPERTIES RUN_SERIAL TRUE)
    endif()
  endforeach()
endfunction()

set(asi "$<TARGET_FILE:SandLoader>")
set(convert_fixtures "${CMAKE_BINARY_DIR}/convert-fixtures")

# ---- Helper modules loaded by the runtime tests
foreach(probe late_module startup_probe)
  add_library(sandloader_${probe} SHARED ${probe}.cpp)
  target_compile_definitions(sandloader_${probe} PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
  set_target_properties(sandloader_${probe} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/runtime-fixture")
endforeach()

# Hermetic stand-ins for SandLoaderConvert.dll with the same C ABI; the second one reports ABI 99.
foreach(fake sandloader_fake_convert sandloader_fake_convert_abi)
  add_library(${fake} SHARED fake_convert.cpp)
  target_include_directories(${fake} PRIVATE ${PROJECT_SOURCE_DIR}/include)
  target_compile_options(${fake} PRIVATE /W4 /permissive- /utf-8)
  set_target_properties(${fake} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/convert-fakes")
endforeach()
target_compile_definitions(sandloader_fake_convert_abi PRIVATE FAKE_CONVERT_ABI=99)
set(fake_convert "$<TARGET_FILE:sandloader_fake_convert>")

# ---- Core library
sandloader_test(crypto)
set_tests_properties(sandloader_crypto PROPERTIES FIXTURES_SETUP crypto_material)
sandloader_test(core)
sandloader_test(build_cache)
sandloader_test(cache)
sandloader_test(compression)
sandloader_test(compression_fallback LIBS sandloader_core sandloader_zopfli)
sandloader_test(discovery LIBS sandloader_core bcrypt CRYPTO)
sandloader_test(live_change_sets CRYPTO)
sandloader_test(live_cleanup TIMEOUT 60)
sandloader_test(live_interiors CRYPTO)
sandloader_test(loose_dlc CRYPTO)
sandloader_test(map_data ARGS "${convert_fixtures}")
sandloader_test(package_archives SOURCE package_archive_tests.cpp CRYPTO)
sandloader_test(package_state CRYPTO)
sandloader_test(packages SOURCE package_tests.cpp)
sandloader_test(resource)
sandloader_test(rpf_view)
sandloader_test(settings)
sandloader_test(visual_settings)
sandloader_test(convert ARGS "${fake_convert}" "$<TARGET_FILE:sandloader_fake_convert_abi>"
  DEPENDS sandloader_fake_convert sandloader_fake_convert_abi TIMEOUT 120 CRYPTO)
sandloader_test(rebuild ARGS "${fake_convert}" DEPENDS sandloader_fake_convert TIMEOUT 180 CRYPTO)
# The real bridge, when ./build.ps1 published it beside SandLoader.asi with its FiveFury.NET fixtures; skipped otherwise.
sandloader_test(convert_real ARGS "$<TARGET_FILE_DIR:SandLoader>/SandLoaderConvert.dll" "${convert_fixtures}" TIMEOUT 120)
set_tests_properties(sandloader_convert_real PROPERTIES SKIP_RETURN_CODE 77)
sandloader_test(check_tool LIBS sandloader_core sandloader_json ARGS "$<TARGET_FILE:SandLoaderCheck>" "${fake_convert}"
  DEPENDS SandLoaderCheck sandloader_fake_convert TIMEOUT 120 CRYPTO)

# ---- Game-side integration
set(game sandloader_game sandloader_json)
sandloader_test(live_files LIBS ${game} CRYPTO)
sandloader_test(native_archetypes LIBS ${game})
sandloader_test(native_archive LIBS ${game})
sandloader_test(native_change_sets LIBS ${game})
sandloader_test(native_cloud_archive LIBS ${game})
sandloader_test(native_clouds LIBS ${game})
sandloader_test(native_interiors LIBS ${game})
sandloader_test(native_map_transaction LIBS ${game} ARGS "${convert_fixtures}")
sandloader_test(native_map_types LIBS ${game})
sandloader_test(native_modifiers LIBS ${game})
sandloader_test(native_mounts LIBS ${game})
sandloader_test(native_package_runtime LIBS ${game})
sandloader_test(native_settings LIBS ${game})
sandloader_test(native_settings_batch LIBS ${game})
sandloader_test(native_streaming LIBS ${game})
sandloader_test(native_visual_transaction LIBS ${game})
sandloader_test(native_work LIBS ${game})

# ---- Runtime (ASI internals and in-game UI)
sandloader_test(raw_io)
sandloader_test(live_visual LIBS ${game})
sandloader_test(loading_progress LIBS sandloader_runtime)
sandloader_test(mods_image LIBS sandloader_runtime)
sandloader_test(mods_menu LIBS sandloader_runtime)
sandloader_test(mods_ui_bridge LIBS sandloader_runtime)

# ---- End to end: load the built ASI into a test process
sandloader_test(runtime LIBS sandloader_core ntdll FIXTURE_DIR runtime-fixture TIMEOUT 30
  ARGS "${asi}" "$<TARGET_FILE:sandloader_late_module>" "$<TARGET_FILE:sandloader_startup_probe>"
  DEPENDS SandLoader sandloader_late_module sandloader_startup_probe)
sandloader_test(enhanced_runtime LIBS sandloader_core ntdll FIXTURE_DIR enhanced-fixture TIMEOUT 30
  ARGS "${asi}" "$<TARGET_FILE:sandloader_startup_probe>" DEPENDS SandLoader sandloader_startup_probe)
sandloader_test(dlc SOURCE dlc_runtime_tests.cpp FIXTURE_DIR dlc-fixture TIMEOUT 30 SERIAL
  ARGS "${asi}" DEPENDS SandLoader MODES unwatched watched explicit whole crypto-missing stranded)
sandloader_test(loose_dlc_runtime FIXTURE_DIR loose-dlc-fixture TIMEOUT 30 CRYPTO ARGS "${asi}" DEPENDS SandLoader)
sandloader_test(package_runtime LIBS sandloader_core ntdll FIXTURE_DIR package-runtime-fixture TIMEOUT 30 SERIAL
  ARGS "${asi}" DEPENDS SandLoader MODES success failure)
sandloader_test(rebuild_runtime FIXTURE_DIR rebuild-fixture TIMEOUT 30 CRYPTO ARGS "${asi}" DEPENDS SandLoader)

# Exit-path test: deliberately built without the loader's compile settings or libraries.
add_executable(sandloader_exit_tests exit_tests.cpp)
target_compile_definitions(sandloader_exit_tests PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
add_dependencies(sandloader_exit_tests SandLoader)
set_target_properties(sandloader_exit_tests PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/exit-fixture")
add_test(NAME sandloader_exit COMMAND sandloader_exit_tests "${asi}")
set_tests_properties(sandloader_exit PROPERTIES TIMEOUT 20)

# ---- Installer and packaging (PowerShell)
find_program(sandloader_powershell NAMES pwsh powershell NO_CACHE)
if(sandloader_powershell)
  add_test(NAME sandloader_install COMMAND "${sandloader_powershell}" -NoProfile -NonInteractive -ExecutionPolicy Bypass
    -File "${CMAKE_CURRENT_SOURCE_DIR}/install_tests.ps1" -BuildDirectory "$<TARGET_FILE_DIR:SandLoader>")
  set_tests_properties(sandloader_install PROPERTIES TIMEOUT 300 RUN_SERIAL TRUE)
else()
  message(STATUS "Neither pwsh nor powershell was found; sandloader_install is not registered")
endif()
