cmake_minimum_required(VERSION 3.25)

set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
  "${CMAKE_CURRENT_SOURCE_DIR}/include/stuttometer/version.hpp"
)
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/include/stuttometer/version.hpp" _stutto_ver_line
     REGEX "^#define STUTTOMETER_VERSION_STRING \"[0-9]+\\.[0-9]+\\.[0-9]+\"")
if(NOT _stutto_ver_line)
  message(FATAL_ERROR "Failed to locate STUTTOMETER_VERSION_STRING in include/stuttometer/version.hpp")
endif()
string(REGEX MATCH "[0-9]+\\.[0-9]+\\.[0-9]+" STUTTOMETER_PROJECT_VERSION "${_stutto_ver_line}")
if(NOT STUTTOMETER_PROJECT_VERSION)
  message(FATAL_ERROR "Failed to parse semantic version from STUTTOMETER_VERSION_STRING: ${_stutto_ver_line}")
endif()

project(
  stuttometer
  VERSION ${STUTTOMETER_PROJECT_VERSION}
  DESCRIPTION "Lightweight Real-Time Windows ETW Stutter & Glitch Diagnostic Utility"
  LANGUAGES CXX RC
)

if(NOT WIN32)
  message(FATAL_ERROR "Stuttometer requires Windows ETW APIs.")
endif()

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(FATAL_ERROR "Stuttometer requires a 64-bit target architecture (x64).")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

option(STUTTO_WERROR "Treat compiler warnings as errors on Stuttometer targets" OFF)

function(stuttometer_apply_warnings target_name)
  if(MSVC)
    target_compile_options(${target_name} PRIVATE /W4 /permissive- /utf-8 /Zc:preprocessor /wd4324)
    if(STUTTO_WERROR)
      target_compile_options(${target_name} PRIVATE /WX)
    endif()
  endif()
endfunction()

add_compile_definitions(
  UNICODE
  _UNICODE
  NOMINMAX
  WIN32_LEAN_AND_MEAN
)

include(FetchContent)

# ------------------------------------------------------------------------------
# Dependencies: nlohmann_json & CLI11
# ------------------------------------------------------------------------------
FetchContent_Declare(
  nlohmann_json
  URL https://github.com/nlohmann/json/releases/download/v3.11.3/json.tar.xz
  URL_HASH SHA256=d6c65aca6b1ed68e7a182f4757257b107ae403032760ed6ef121c9d55e81757d
)

FetchContent_Declare(
  CLI11
  URL https://github.com/CLIUtils/CLI11/archive/refs/tags/v2.4.2.tar.gz
  URL_HASH SHA256=f2d893a65c3b1324c50d4e682c0cdc021dd0477ae2c048544f39eed6654b699a
)

FetchContent_MakeAvailable(nlohmann_json CLI11)

# ------------------------------------------------------------------------------
# Core Library: stuttometer_core
# ------------------------------------------------------------------------------
# 画面に表示する文(lang/*.json)。exe の中にも入れておき、lang フォルダが無くても動くようにする。
# (Stuttometer（勝手に！）日本語版 で追加した部分)
set(STUTTO_LANG_DIR "${CMAKE_CURRENT_SOURCE_DIR}/lang")
set(STUTTO_LANG_IDS "ja,en")
set(STUTTO_LANG_CPP "${CMAKE_CURRENT_BINARY_DIR}/generated/lang_embedded.cpp")
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/generated")
add_custom_command(
  OUTPUT "${STUTTO_LANG_CPP}"
  COMMAND ${CMAKE_COMMAND} "-DLANG_DIR=${STUTTO_LANG_DIR}" "-DLANG_IDS=${STUTTO_LANG_IDS}" "-DOUT=${STUTTO_LANG_CPP}"
          -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedLanguages.cmake"
  DEPENDS
    "${STUTTO_LANG_DIR}/ja.json"
    "${STUTTO_LANG_DIR}/en.json"
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedLanguages.cmake"
  COMMENT "Embedding language files (lang/*.json)"
  VERBATIM
)
# 組み立てた exe の隣にも lang フォルダを置く。テストも、配布する時と同じ形(ファイルから読み込む形)で動く。
# (Visual Studio のように、exe を Release や Debug のフォルダに分けて置く組み立て方でも、exe と同じフォルダに置く)
add_custom_target(stuttometer_lang_files ALL
  COMMAND ${CMAKE_COMMAND} -E copy_directory "${STUTTO_LANG_DIR}" "$<TARGET_FILE_DIR:stuttometer_gui>/lang"
  COMMENT "Copying language files next to the executables"
  VERBATIM
)

add_library(stuttometer_core STATIC
  src/i18n.cpp
  src/ui_text.cpp
  ${STUTTO_LANG_CPP}
  src/flight_recorder.cpp
  src/etw_session.cpp
  src/trigger_engine.cpp
  src/session_benchmark.cpp
  src/save_dir.cpp
  src/pc_info.cpp
  src/ai_text.cpp
  src/network_analyzer.cpp
  src/network_monitor.cpp
  src/network_report.cpp
  src/session_bundle.cpp
  src/correlator.cpp
  src/json_reporter.cpp
  src/privilege_utils.cpp
  src/csv_exporter.cpp
  src/ndjson_writer.cpp
  src/cli_parser.cpp
  src/etw_handlers_dxgi.cpp
  src/etw_handlers_dxgkrnl.cpp
  src/etw_handlers_user_providers.cpp
  src/etw_handlers_memory.cpp
  src/etw_handlers_kernel_mof.cpp
  src/gui_config.cpp
  src/process_watcher.cpp
  src/detection_presets.cpp
  src/display_strings.cpp
)

target_include_directories(stuttometer_core
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
  PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_link_libraries(stuttometer_core
  PUBLIC
    nlohmann_json::nlohmann_json
    advapi32
    psapi
    user32
    setupapi
  PRIVATE
    tdh
    iphlpapi
    cfgmgr32
    powrprof
    shell32
    ole32
    CLI11::CLI11
)

target_compile_features(stuttometer_core PUBLIC cxx_std_20)
stuttometer_apply_warnings(stuttometer_core)
add_dependencies(stuttometer_core stuttometer_lang_files)

# ------------------------------------------------------------------------------
# Main Executable (CLI): stuttometer
# ------------------------------------------------------------------------------
add_executable(stuttometer
  src/main.cpp
)

target_link_libraries(stuttometer
  PRIVATE
    stuttometer_core
    CLI11::CLI11
    synchronization
)

target_compile_features(stuttometer PRIVATE cxx_std_20)
stuttometer_apply_warnings(stuttometer)

# ------------------------------------------------------------------------------
# GUI Executable: stuttometer_gui (Native Win32 Subsystem)
# ------------------------------------------------------------------------------
add_executable(stuttometer_gui WIN32
  src/gui/main_gui.cpp
  src/gui/sound_cues.cpp
  src/gui/theme.cpp
  src/gui/gui_state.cpp
  src/gui/dark_controls.cpp
  src/gui/gui_helpers.cpp
  src/gui/scroll_view.cpp
  src/gui/export_utils.cpp
  src/gui/save_notice.cpp
  src/gui/print_screen.cpp
  src/gui/single_instance.cpp
  src/gui/settings_dialog.cpp
  src/gui/gui_controller.cpp
  src/gui/card_renderer.cpp
  src/gui/osd_toast.cpp
  src/gui/benchmark_view.cpp
  src/gui/resources.rc
  src/gui/stuttometer_gui.manifest
)

set_source_files_properties(
  src/gui/resources.rc
  PROPERTIES OBJECT_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/gui/stuttometer_gui.manifest;${CMAKE_CURRENT_SOURCE_DIR}/include/stuttometer/version.hpp;${CMAKE_CURRENT_SOURCE_DIR}/src/gui/resource.h;${CMAKE_CURRENT_SOURCE_DIR}/src/gui/app_icon.ico"
)

target_include_directories(stuttometer_gui
  PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/gui
)

target_link_libraries(stuttometer_gui
  PRIVATE
    stuttometer_core
    user32
    gdi32
    gdiplus
    comctl32
    comdlg32
    dwmapi
    uxtheme
    shell32
    winmm
    advapi32
    psapi
    ole32
)

target_compile_features(stuttometer_gui PRIVATE cxx_std_20)
stuttometer_apply_warnings(stuttometer_gui)

# Administrator elevation (level='requireAdministrator'), PerMonitorV2 DPI awareness,
# and Common Controls v6 are embedded directly via src/gui/stuttometer_gui.manifest.
# /MANIFESTUAC:NO prevents MSVC from injecting a conflicting default asInvoker UAC snippet.
if(MSVC)
  target_link_options(stuttometer_gui PRIVATE "/MANIFESTUAC:NO")
endif()

option(STUTTO_KILL_BEFORE_BUILD "Kill running stuttometer_gui before link" OFF)

if(WIN32 AND STUTTO_KILL_BEFORE_BUILD)
  add_custom_command(
    TARGET stuttometer_gui PRE_LINK
    COMMAND cmd /c "taskkill /F /IM $<TARGET_FILE_NAME:stuttometer_gui> >nul 2>&1 || exit 0"
    COMMENT "Ensuring stuttometer_gui is not locked before linking"
  )
endif()

# ------------------------------------------------------------------------------
# Testing & Verification Targets
# ------------------------------------------------------------------------------
enable_testing()

# テストの中身は、テストごとに1つの DLL にして、いつも同じ1つの exe(test_host)で読み込んで動かす。
# 共通の部分を直した時に、新しくなる exe を減らすため(ウイルス対策ソフトには、中身が新しい exe が動くたびに
# 検査する物がある。DLL は検査されない)。テストのファイル(tests/test_*.cpp)は、exe の時と同じ物を使う。
# 自分の exe の名前を使う3つ(test_etw_session・test_cli_args・test_edition)は、exe のまま残す。
# (Stuttometer（勝手に！）日本語版 で追加した部分)
add_executable(test_host
  tests/test_host.cpp
)
stuttometer_apply_warnings(test_host)
if(MSVC)
  # 組み立てた時刻を入れない(何度組み立て直しても、1バイトも変わらないようにする)
  target_compile_options(test_host PRIVATE /Brepro)
  target_link_options(test_host PRIVATE /Brepro /INCREMENTAL:NO)
endif()

function(stuttometer_add_test_dll target_name)
  add_library(${target_name} MODULE ${ARGN} tests/test_entry.cpp)
  add_dependencies(${target_name} test_host)
endfunction()

stuttometer_add_test_dll(test_flight_recorder
  tests/test_flight_recorder.cpp
)
target_link_libraries(test_flight_recorder PRIVATE stuttometer_core)
stuttometer_apply_warnings(test_flight_recorder)
add_test(NAME test_flight_recorder COMMAND test_host $<TARGET_FILE:test_flight_recorder>)
set_tests_properties(test_flight_recorder PROPERTIES TIMEOUT 30)

stuttometer_add_test_dll(test_correlator
  tests/test_correlator.cpp
)
target_link_libraries(test_correlator PRIVATE stuttometer_core)
stuttometer_apply_warnings(test_correlator)
add_test(NAME test_correlator COMMAND test_host $<TARGET_FILE:test_correlator>)
set_tests_properties(test_correlator PROPERTIES TIMEOUT 30)

stuttometer_add_test_dll(test_json_schema
  tests/test_json_schema.cpp
)
target_link_libraries(test_json_schema PRIVATE stuttometer_core)
stuttometer_apply_warnings(test_json_schema)
add_test(NAME test_json_schema COMMAND test_host $<TARGET_FILE:test_json_schema>)
set_tests_properties(test_json_schema PROPERTIES TIMEOUT 30)

stuttometer_add_test_dll(test_etw_constants
  tests/test_etw_constants.cpp
)
target_link_libraries(test_etw_constants PRIVATE stuttometer_core)
stuttometer_apply_warnings(test_etw_constants)
add_test(NAME test_etw_constants COMMAND test_host $<TARGET_FILE:test_etw_constants>)
set_tests_properties(test_etw_constants PROPERTIES TIMEOUT 30)

add_executable(test_etw_session
  tests/test_etw_session.cpp
)
target_link_libraries(test_etw_session PRIVATE stuttometer_core)
stuttometer_apply_warnings(test_etw_session)
add_test(NAME test_etw_session COMMAND test_etw_session)
set_tests_properties(test_etw_session PROPERTIES TIMEOUT 30)

stuttometer_add_test_dll(test_kernel_present_tracking
  tests/test_kernel_present_tracking.cpp
)
target_link_libraries(test_kernel_present_tracking PRIVATE stuttometer_core)
stuttometer_apply_warnings(test_kernel_present_tracking)
add_test(NAME test_kernel_present_tracking COMMAND test_host $<TARGET_FILE:test_kernel_present_tracking>)
set_tests_properties(test_kernel_present_tracking PROPERTIES TIMEOUT 30)

stuttometer_add_test_dll(test_frame_pacing
  tests/test_frame_pacing.cpp
)
target_link_libraries(test_frame_pacing PRIVATE stuttometer_core)
stuttometer_apply_warnings(test_frame_pacing)
add_test(NAME test_frame_pacing COMMAND test_host $<TARGET_FILE:test_frame_pacing>)
set_tests_properties(test_frame_pacing PROPERTIES TIMEOUT 30)

stuttometer_add_test_dll(test_attribution
  tests/test_attribution.cpp
)
target_link_libraries(test_attribution PRIVATE stuttometer_core)
stuttometer_apply_warnings(test_attribution)
add_test(NAME test_attribution COMMAND test_host $<TARGET_FILE:test_attribution>)
set_tests_properties(test_attribution PROPERTIES TIMEOUT 30)

stuttometer_add_test_dll(test_frame_timeline
  tests/test_frame_timeline.cpp
)
target_link_libraries(test_frame_timeline PRIVATE stuttometer_core)
stuttometer_apply_warnings(test_frame_timeline)
add_test(NAME test_frame_timeline COMMAND test_host $<TARGET_FILE:test_frame_timeline>)
set_tests_properties(test_frame_timeline PROPERTIES TIMEOUT 30)

stuttometer_add_test_dll(test_csv_exporter
  tests/test_csv_exporter.cpp
)
target_link_libraries(test_csv_exporter PRIVATE stuttometer_core)
stuttometer_apply_warnings(test_csv_exporter)
add_test(NAME test_csv_exporter COMMAND test_host $<TARGET_FILE:test_csv_exporter>)
set_tests_properties(test_csv_exporter PROPERTIES TIMEOUT 30)

stuttometer_add_test_dll(test_ndjson_writer
  tests/test_ndjson_writer.cpp
)
target_link_libraries(test_ndjson_writer PRIVATE stuttometer_core)
stuttometer_apply_warnings(test_ndjson_writer)
add_test(NAME test_ndjson_writer COMMAND test_host $<TARGET_FILE:test_ndjson_writer>)
set_tests_properties(test_ndjson_writer PROPERTIES TIMEOUT 30)

stuttometer_add_test_dll(test_session_bundle
  tests/test_session_bundle.cpp
)
target_link_libraries(test_session_bundle PRIVATE stuttometer_core)
stuttometer_apply_warnings(test_session_bundle)
add_test(NAME test_session_bundle COMMAND test_host $<TARGET_FILE:test_session_bundle>)
set_tests_properties(test_session_bundle PROPERTIES TIMEOUT 30)

stuttometer_add_test_dll(test_report_serialization_consistency
  tests/test_report_serialization_consistency.cpp
)
target_link_libraries(test_report_serialization_consistency PRIVATE stuttometer_core)
stuttometer_apply_warnings(test_report_serialization_consistency)
add_test(NAME test_report_serialization_consistency COMMAND test_host $<TARGET_FILE:test_report_serialization_consistency>)
set_tests_properties(test_report_serialization_consistency PROPERTIES TIMEOUT 30)

stuttometer_add_test_dll(test_card_renderer
  tests/test_card_renderer.cpp
  src/gui/card_renderer.cpp
  src/gui/theme.cpp
  src/gui/osd_toast.cpp
)
target_include_directories(test_card_renderer
  PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/gui
)
target_link_libraries(test_card_renderer
  PRIVATE
    stuttometer_core
    gdiplus
    ole32
    gdi32
    user32
    dwmapi
    uxtheme
)
stuttometer_apply_warnings(test_card_renderer)
add_test(NAME test_card_renderer COMMAND test_host $<TARGET_FILE:test_card_renderer>)
set_tests_properties(test_card_renderer PROPERTIES TIMEOUT 30)

stuttometer_add_test_dll(test_session_benchmark
  tests/test_session_benchmark.cpp
)
target_link_libraries(test_session_benchmark PRIVATE stuttometer_core)
stuttometer_apply_warnings(test_session_benchmark)
add_test(NAME test_session_benchmark COMMAND test_host $<TARGET_FILE:test_session_benchmark>)
set_tests_properties(test_session_benchmark PROPERTIES TIMEOUT 30)

add_executable(test_cli_args
  tests/test_cli_args.cpp
)
target_link_libraries(test_cli_args PRIVATE stuttometer_core)
add_dependencies(test_cli_args stuttometer)
stuttometer_apply_warnings(test_cli_args)
add_test(NAME test_cli_args COMMAND test_cli_args)
set_tests_properties(test_cli_args PROPERTIES TIMEOUT 30)

stuttometer_add_test_dll(test_gui_settings
  tests/test_gui_settings.cpp
)
target_link_libraries(test_gui_settings PRIVATE stuttometer_core)
stuttometer_apply_warnings(test_gui_settings)
add_test(NAME test_gui_settings COMMAND test_host $<TARGET_FILE:test_gui_settings>)
set_tests_properties(test_gui_settings PROPERTIES TIMEOUT 30)

stuttometer_add_test_dll(test_report_filtering
  tests/test_report_filtering.cpp
)
target_link_libraries(test_report_filtering PRIVATE stuttometer_core)
stuttometer_apply_warnings(test_report_filtering)
add_test(NAME test_report_filtering COMMAND test_host $<TARGET_FILE:test_report_filtering>)
set_tests_properties(test_report_filtering PROPERTIES TIMEOUT 30)

stuttometer_add_test_dll(test_judder_episodes
  tests/test_judder_episodes.cpp
)
target_link_libraries(test_judder_episodes PRIVATE stuttometer_core)
stuttometer_apply_warnings(test_judder_episodes)
add_test(NAME test_judder_episodes COMMAND test_host $<TARGET_FILE:test_judder_episodes>)
set_tests_properties(test_judder_episodes PROPERTIES TIMEOUT 30)

stuttometer_add_test_dll(test_id_remapper
  tests/test_id_remapper.cpp
)
target_link_libraries(test_id_remapper PRIVATE stuttometer_core)
stuttometer_apply_warnings(test_id_remapper)
add_test(NAME test_id_remapper COMMAND test_host $<TARGET_FILE:test_id_remapper>)
set_tests_properties(test_id_remapper PROPERTIES TIMEOUT 30)

stuttometer_add_test_dll(test_async_report_writer
  tests/test_async_report_writer.cpp
)
target_link_libraries(test_async_report_writer PRIVATE stuttometer_core)
stuttometer_apply_warnings(test_async_report_writer)
add_test(NAME test_async_report_writer COMMAND test_host $<TARGET_FILE:test_async_report_writer>)
set_tests_properties(test_async_report_writer PROPERTIES TIMEOUT 30)

stuttometer_add_test_dll(test_gui_helpers
  tests/test_gui_helpers.cpp
  src/gui/sound_cues.cpp
  src/gui/theme.cpp
  src/gui/dark_controls.cpp
  src/gui/gui_helpers.cpp
  src/gui/scroll_view.cpp
)
target_include_directories(test_gui_helpers
  PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/gui
)
target_link_libraries(test_gui_helpers
  PRIVATE
    stuttometer_core
    user32
    gdi32
    comctl32
    comdlg32
    dwmapi
    uxtheme
    winmm
)
stuttometer_apply_warnings(test_gui_helpers)
add_test(NAME test_gui_helpers COMMAND test_host $<TARGET_FILE:test_gui_helpers>)
set_tests_properties(test_gui_helpers PROPERTIES TIMEOUT 30)






# 言語ファイルの検査(Stuttometer（勝手に！）日本語版 で追加した部分)
stuttometer_add_test_dll(test_i18n
  tests/test_i18n.cpp
  tests/scenario_reports.cpp
)
target_link_libraries(test_i18n PRIVATE stuttometer_core)
stuttometer_apply_warnings(test_i18n)
add_test(NAME test_i18n COMMAND test_host $<TARGET_FILE:test_i18n>)
set_tests_properties(test_i18n PROPERTIES TIMEOUT 30)

# 日本語版で足した部分と、変えた動きの検査
add_executable(test_edition
  tests/test_edition.cpp
  tests/scenario_reports.cpp
)
target_link_libraries(test_edition PRIVATE stuttometer_core)
stuttometer_apply_warnings(test_edition)
add_test(NAME test_edition COMMAND test_edition)
set_tests_properties(test_edition PROPERTIES TIMEOUT 60)

# 「AI 用にコピー」の文の検査(日本語版で追加)
stuttometer_add_test_dll(test_ai_text
  tests/test_ai_text.cpp
  tests/scenario_reports.cpp
)
target_link_libraries(test_ai_text PRIVATE stuttometer_core)
target_compile_definitions(test_ai_text PRIVATE STUTTO_TEST_WMAIN)
stuttometer_apply_warnings(test_ai_text)
add_test(NAME test_ai_text COMMAND test_host $<TARGET_FILE:test_ai_text>)
set_tests_properties(test_ai_text PROPERTIES TIMEOUT 60)

# 通信の遅延と中断の記録の検査(日本語版で追加)。本物の通信は使わない
stuttometer_add_test_dll(test_network
  tests/test_network.cpp
)
target_link_libraries(test_network PRIVATE stuttometer_core)
stuttometer_apply_warnings(test_network)
add_test(NAME test_network COMMAND test_host $<TARGET_FILE:test_network>)
set_tests_properties(test_network PROPERTIES TIMEOUT 60)

# 画面を測る道具(日本語版で追加)。窓を開くので ctest には登録しない。
# 見えない画面の上で動かす: tools/quiet_run test_screens.exe <結果を入れるフォルダ>
if(MSVC)
  add_executable(test_screens
    tests/test_screens.cpp
    tests/screen_probe.cpp
    tests/scenario_reports.cpp
    src/gui/sound_cues.cpp
    src/gui/theme.cpp
    src/gui/gui_state.cpp
    src/gui/dark_controls.cpp
    src/gui/gui_helpers.cpp
    src/gui/scroll_view.cpp
    src/gui/export_utils.cpp
    src/gui/save_notice.cpp
    src/gui/print_screen.cpp
    src/gui/single_instance.cpp
    src/gui/settings_dialog.cpp
    src/gui/gui_controller.cpp
    src/gui/card_renderer.cpp
    src/gui/osd_toast.cpp
    src/gui/benchmark_view.cpp
  )
  set_source_files_properties(tests/screen_probe.cpp PROPERTIES COMPILE_DEFINITIONS SCREEN_PROBE_IMPLEMENTATION)
  target_include_directories(test_screens PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/gui
    ${CMAKE_CURRENT_SOURCE_DIR}/tests
  )
  target_compile_options(test_screens PRIVATE /FIscreen_probe.hpp)
  target_link_libraries(test_screens PRIVATE
    stuttometer_core user32 gdi32 gdiplus comctl32 comdlg32 dwmapi uxtheme shell32 winmm advapi32 psapi ole32
  )
  target_link_options(test_screens PRIVATE
    "/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'"
  )
  stuttometer_apply_warnings(test_screens)
endif()
