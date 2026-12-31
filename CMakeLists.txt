cmake_minimum_required(VERSION 3.20)
project(hkrime-win LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT WIN32)
  message(WARNING "hkrime-win targets Windows (MSVC). Configure on Windows 10/11 with Visual Studio 2022 Build Tools.")
endif()

set(HKRIME_CORE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../hkrime-core" CACHE PATH "Path to hkrime-core source tree")
if(NOT EXISTS "${HKRIME_CORE_DIR}/CMakeLists.txt")
  message(FATAL_ERROR "hkrime-core not found at HKRIME_CORE_DIR=${HKRIME_CORE_DIR}")
endif()

# Static CRT (/MT) so HkrimeServer.exe and HkrimeTsf.dll have zero external VC++ Redist dependency.
if(MSVC)
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

set(HKRIME_BUILD_TESTS OFF CACHE BOOL "" FORCE)
add_subdirectory("${HKRIME_CORE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/hkrime-core" EXCLUDE_FROM_ALL)

# 1. HkrimeServer.exe: lean background engine + Direct2D candidate/panel UI + Tray
set(SYMBOL_RES_DIR "${CMAKE_CURRENT_SOURCE_DIR}/src/res/symbols")
configure_file(src/res/symbols.rc.in "${CMAKE_CURRENT_BINARY_DIR}/symbols.rc" @ONLY)
add_executable(HkrimeServer WIN32
  src/common/config.cc
  src/common/candidate_policy.cc
  src/common/clipboard_store.cc
  src/common/model_downloader.cc
  src/common/schema_meta.cc
  src/common/symbol_repo.cc
  src/server/main.cc
  src/server/candidate_window.cc
  src/server/footer_plugin.cc
  src/server/handwriting_window.cc
  src/server/tool_panel_window.cc
  src/server/app.manifest
  src/res/hkrime.rc
  "${CMAKE_CURRENT_BINARY_DIR}/symbols.rc"
)
target_include_directories(HkrimeServer PRIVATE
  src
  "${HKRIME_CORE_DIR}/third_party"
)
target_link_libraries(HkrimeServer PRIVATE
  hkrime_core advapi32 user32 gdi32 shell32 comctl32 d2d1 d3d11 dxgi dcomp dwrite dwmapi winhttp bcrypt
)
target_compile_definitions(HkrimeServer PRIVATE
  UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS
)
if(MSVC)
  target_compile_options(HkrimeServer PRIVATE /utf-8 /W3)
endif()

# 1b. HkrimeSettings.exe: standalone on-demand WebView2 Settings & Onboarding app
set(WEBVIEW2_SDK_DIR "C:/dev/webview2" CACHE PATH "Path to unpacked Microsoft.Web.WebView2 NuGet package")
if(EXISTS "${WEBVIEW2_SDK_DIR}/build/native/include/WebView2.h")
  set_source_files_properties(src/res/settings_ui.rc PROPERTIES
    OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/settings/settings_ui.html"
  )
  add_executable(HkrimeSettings WIN32
    src/common/config.cc
    src/common/model_downloader.cc
    src/common/schema_meta.cc
    src/settings/settings_main.cc
    src/server/app.manifest
    src/res/hkrime.rc
    src/res/settings_ui.rc
  )
  target_include_directories(HkrimeSettings PRIVATE
    src
    "${HKRIME_CORE_DIR}/include"
    "${HKRIME_CORE_DIR}/third_party"
    "${WEBVIEW2_SDK_DIR}/build/native/include"
  )
  target_link_libraries(HkrimeSettings PRIVATE
    "${WEBVIEW2_SDK_DIR}/build/native/x64/WebView2LoaderStatic.lib"
    advapi32 user32 gdi32 shell32 ole32 dwmapi winhttp bcrypt
  )
  target_compile_definitions(HkrimeSettings PRIVATE
    UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS HKRIME_NO_CORE_ENGINE
  )
  if(MSVC)
    target_compile_options(HkrimeSettings PRIVATE /utf-8 /W3)
  endif()
else()
  message(WARNING "WebView2 SDK not found at WEBVIEW2_SDK_DIR=${WEBVIEW2_SDK_DIR}; skipping HkrimeSettings.exe")
endif()

# 2. HkrimeTsf.dll: ultra-thin TSF COM text service
add_library(HkrimeTsf SHARED
  src/tsf/dll_main.cc
  src/tsf/text_service.cc
  src/tsf/hkrime_tsf.def
  src/res/hkrime.rc
)
target_include_directories(HkrimeTsf PRIVATE src)
target_link_libraries(HkrimeTsf PRIVATE ole32 oleaut32 advapi32 user32)
target_compile_definitions(HkrimeTsf PRIVATE
  UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX
)
if(MSVC)
  target_compile_options(HkrimeTsf PRIVATE /utf-8 /W3)
endif()

# 3. hkrime_win_smoke.exe: console smoke test for hkrime-core on Windows
add_executable(hkrime_win_smoke
  src/tests/win_smoke_test.cc
  src/server/app.manifest
)
target_link_libraries(hkrime_win_smoke PRIVATE hkrime_core)
target_compile_definitions(hkrime_win_smoke PRIVATE
  WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS
)
if(MSVC)
  target_compile_options(hkrime_win_smoke PRIVATE /utf-8 /W3)
endif()

# 4. hkrime_win_policy_test.exe: pure logic tests for Android-aligned panel policies
add_executable(hkrime_win_policy_test
  src/tests/policy_test.cc
  src/common/candidate_policy.cc
  src/common/clipboard_store.cc
  src/common/symbol_repo.cc
)
target_include_directories(hkrime_win_policy_test PRIVATE src)
target_compile_definitions(hkrime_win_policy_test PRIVATE
  UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS
)
if(MSVC)
  target_compile_options(hkrime_win_policy_test PRIVATE /utf-8 /W3)
endif()

# 5. hkrime_win_bench.exe: engine vs frontend IPC latency & regression benchmark suite
add_executable(hkrime_win_bench
  src/tests/bench_suite.cc
  src/common/config.cc
  src/server/app.manifest
)
target_include_directories(hkrime_win_bench PRIVATE
  src
  "${HKRIME_CORE_DIR}/third_party"
)
target_link_libraries(hkrime_win_bench PRIVATE hkrime_core advapi32 user32)
target_compile_definitions(hkrime_win_bench PRIVATE
  UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS
)
if(MSVC)
  target_compile_options(hkrime_win_bench PRIVATE /utf-8 /W3)
endif()

# 6. hkrime_win_stress.exe: live Named Pipe concurrency, IPC fuzz & UI/marquee stress suite
add_executable(hkrime_win_stress
  src/tests/stress_suite.cc
  src/server/app.manifest
)
target_include_directories(hkrime_win_stress PRIVATE src)
target_link_libraries(hkrime_win_stress PRIVATE advapi32 user32)
target_compile_definitions(hkrime_win_stress PRIVATE
  UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS
)
if(MSVC)
  target_compile_options(hkrime_win_stress PRIVATE /utf-8 /W3)
endif()

# 7. hkrime_win_settings_test.exe: Settings config.toml round-trip & theme palette unit tests
add_executable(hkrime_win_settings_test
  src/tests/settings_config_test.cc
  src/common/config.cc
)
target_include_directories(hkrime_win_settings_test PRIVATE
  src
  "${HKRIME_CORE_DIR}/include"
  "${HKRIME_CORE_DIR}/third_party"
)
target_link_libraries(hkrime_win_settings_test PRIVATE advapi32 user32 shell32)
target_compile_definitions(hkrime_win_settings_test PRIVATE
  UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS HKRIME_NO_CORE_ENGINE
)
if(MSVC)
  target_compile_options(hkrime_win_settings_test PRIVATE /utf-8 /W3)
endif()

# 8. hkrime_win_parity_test.exe: isolated end-to-end parity suite aligned with IBus & Android
add_executable(hkrime_win_parity_test
  src/tests/parity_suite.cc
  src/common/config.cc
  src/server/app.manifest
)
target_include_directories(hkrime_win_parity_test PRIVATE
  src
  "${HKRIME_CORE_DIR}/include"
  "${HKRIME_CORE_DIR}/third_party"
)
target_link_libraries(hkrime_win_parity_test PRIVATE advapi32 user32 shell32 psapi)
target_compile_definitions(hkrime_win_parity_test PRIVATE
  UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS HKRIME_NO_CORE_ENGINE
)
if(MSVC)
  target_compile_options(hkrime_win_parity_test PRIVATE /utf-8 /W3)
endif()
