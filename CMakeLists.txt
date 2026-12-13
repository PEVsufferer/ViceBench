# SPDX-License-Identifier: GPL-3.0-or-later
cmake_minimum_required(VERSION 3.20)
project(ViceBench VERSION 1.0.0 LANGUAGES CXX)

if(NOT MSVC)
    message(FATAL_ERROR "ViceBench builds with MSVC (Windows only)")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# Static CRT: ViceBench.exe runs without the VC++ redistributable.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
add_compile_definitions(UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
set(VB_FLAGS /W4 /WX /permissive- /EHsc /utf-8)

# One version source: project(VERSION) -> build/gen/version.h + version.rc, also read by package_release.ps1.
configure_file(src/version.h.in ${CMAKE_BINARY_DIR}/gen/version.h @ONLY)
configure_file(src/version.rc.in ${CMAKE_BINARY_DIR}/gen/version.rc @ONLY)

add_library(vicebench_core STATIC src/core/analysis.cpp src/core/settings_lock.cpp src/core/report.cpp)
target_include_directories(vicebench_core PUBLIC src/core)
target_compile_options(vicebench_core PRIVATE ${VB_FLAGS})

add_executable(ViceBench
    src/app/main.cpp src/app/etw_session.cpp src/app/wgc_capture.cpp
    src/app/cache_watch.cpp src/app/game_process.cpp
    ${CMAKE_BINARY_DIR}/gen/version.rc)
target_include_directories(ViceBench PRIVATE src/app ${CMAKE_BINARY_DIR}/gen)
target_link_libraries(ViceBench PRIVATE vicebench_core advapi32 d3d11 dxgi windowscodecs windowsapp ole32)
target_compile_options(ViceBench PRIVATE ${VB_FLAGS})

# Tests: unit tests, plus an off-screen D3D12 stand-in game driven end to end through Run-ViceBench.bat.
enable_testing()
add_executable(vicebench_tests tests/unit_tests.cpp)
target_link_libraries(vicebench_tests PRIVATE vicebench_core)
target_compile_options(vicebench_tests PRIVATE ${VB_FLAGS})
add_test(NAME unit COMMAND vicebench_tests)

add_executable(ViceBenchMockGame WIN32 tests/mock_game.cpp)
target_link_libraries(ViceBenchMockGame PRIVATE d3d12 dxgi)
target_compile_options(ViceBenchMockGame PRIVATE ${VB_FLAGS})
add_test(NAME mock_run COMMAND powershell -NoProfile -ExecutionPolicy Bypass -File ${CMAKE_SOURCE_DIR}/tests/mock_run.ps1
    -ViceBench $<TARGET_FILE:ViceBench> -Mock $<TARGET_FILE:ViceBenchMockGame> -Bat ${CMAKE_SOURCE_DIR}/Run-ViceBench.bat)
set_tests_properties(mock_run PROPERTIES TIMEOUT 420)
