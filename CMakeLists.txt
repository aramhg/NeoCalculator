# SPDX-License-Identifier: GPL-3.0-or-later
# CMake project for CLion and the command line (Linux host).
#
#   numos-emulator   the calculator in a desktop window; needs libsdl2-dev
#   s31-tests        board, math, API and Giac tests; run them with ctest
#   firmware-s31     ESP32-S31 firmware through tools/s31/build.py, on demand:
#                    the first run downloads about 1.2 GB of tools
#
# platformio.ini stays the source of truth for the emulator's file list.
cmake_minimum_required(VERSION 3.20)
project(NeoCalculator LANGUAGES C CXX)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Debug)
endif()
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Giac needs about 400 MB of memory per compiler process. Without a limit Ninja
# starts one process per CPU thread and can exhaust the memory of the computer.
set(NUMOS_JOBS 6 CACHE STRING "Compiler processes that run at the same time")
set_property(GLOBAL PROPERTY JOB_POOLS numos_compile=${NUMOS_JOBS})
set(CMAKE_JOB_POOL_COMPILE numos_compile)

find_package(Python3 3.11 REQUIRED COMPONENTS Interpreter)
include(CTest)

# --- Tests of the S31 code -------------------------------------------------
set(S31_TESTS "${PROJECT_SOURCE_DIR}/tests/s31")

function(numos_s31_test name)
    add_executable(${name} ${ARGN})
    target_include_directories(${name} PRIVATE "${S31_TESTS}/fakes" src)
    target_compile_options(${name} PRIVATE -O1 -g -Wall -Wextra
        -fsanitize=address,undefined)
    target_link_options(${name} PRIVATE -fsanitize=address,undefined)
endfunction()

numos_s31_test(board_test
    tests/s31/board_test.cpp
    src/board/s31/Ili8961Panel.cpp
    src/board/s31/PowerManager.cpp
    src/board/s31/Tca8418.cpp
    src/drivers/Keyboard.cpp
    src/input/KeySemanticResolver.cpp
    src/input/KeyboardManager.cpp
    src/input/ProductionKeypadScanner.cpp)
target_compile_definitions(board_test PRIVATE
    ARDUINO=10607 ARDUINO_USB_MODE=1 ARDUINO_USB_CDC_ON_BOOT=1
    NUMOS_BOARD_CALC_S31=1)

numos_s31_test(math_test
    tests/s31/math_test.cpp
    src/apps/StatsEngine.cpp
    src/math/MathAnalysis.cpp)

file(GLOB FONT_SOURCES CONFIGURE_DEPENDS src/math/font/*.cpp)
numos_s31_test(api_test
    tests/s31/api_test.cpp
    src/math/api/MathApi.cpp
    src/math/api/NodeShape.cpp
    src/math/api/NumberBounds.cpp
    src/math/service/MathService.cpp
    src/math/MathAST.cpp
    ${FONT_SOURCES})
find_package(Threads REQUIRED)
target_link_libraries(api_test PRIVATE Threads::Threads)
# api_test ends the memory of a copy at a chosen allocation.
target_compile_definitions(api_test PRIVATE NUMOS_MATH_AST_TEST_ALLOCATOR)

foreach(test IN ITEMS math_test api_test)
    target_compile_options(${test} PRIVATE -fno-sanitize-recover=undefined)
endforeach()

add_test(NAME board COMMAND board_test "${S31_TESTS}/keys-9x6.csv")
add_test(NAME math COMMAND math_test)
add_test(NAME api COMMAND api_test)
add_test(NAME api_dependencies COMMAND "${Python3_EXECUTABLE}" "${S31_TESTS}/api_deps.py")
add_custom_target(s31-tests DEPENDS board_test math_test api_test)

# --- ESP32-S31 firmware ----------------------------------------------------
if(DEFINED ENV{CALC_S31_TOOLCHAIN})
    set(S31_TOOLCHAIN_DEFAULT "$ENV{CALC_S31_TOOLCHAIN}")
else()
    set(S31_TOOLCHAIN_DEFAULT "$ENV{HOME}/.cache/calc-s31-toolchain")
endif()
set(CALC_S31_TOOLCHAIN "${S31_TOOLCHAIN_DEFAULT}" CACHE PATH
    "Directory of the ESP32-S31 toolchain")

set(S31_BUILD "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/s31/build.py"
    --toolchain "${CALC_S31_TOOLCHAIN}")
add_custom_target(firmware-s31
    COMMAND ${S31_BUILD} fetch
    COMMAND ${S31_BUILD} build -- -j "${NUMOS_JOBS}"
    WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
    USES_TERMINAL VERBATIM)

# --- Desktop emulator ------------------------------------------------------
find_package(SDL2 QUIET)
if(NOT SDL2_FOUND)
    message(WARNING "SDL2 not found, so there is no numos-emulator target. "
        "Run: sudo apt install libsdl2-dev, then reload the CMake project.")
    return()
endif()

include(FetchContent)
# The same archive and digest as in tools/s31/build.py. SOURCE_SUBDIR names a
# directory without a CMakeLists.txt: only the sources are wanted.
FetchContent_Declare(lvgl
    URL https://codeload.github.com/lvgl/lvgl/tar.gz/refs/tags/v9.5.0
    URL_HASH SHA256=34a955cdf3a2d005507b704e87357af669a114523b6d3f77b5344fdc68717bc6
    DOWNLOAD_NAME lvgl-9.5.0.tar.gz
    DOWNLOAD_EXTRACT_TIMESTAMP ON
    SOURCE_SUBDIR sources-only)
FetchContent_MakeAvailable(lvgl)

set(EMULATOR_SOURCES_FILE "${PROJECT_BINARY_DIR}/generated/emulator_sources.cmake")
execute_process(
    COMMAND "${Python3_EXECUTABLE}" scripts/emulator_sources.py
            --repo . --cmake "${EMULATOR_SOURCES_FILE}"
    WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
    COMMAND_ERROR_IS_FATAL ANY)
include("${EMULATOR_SOURCES_FILE}")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS platformio.ini)

add_library(numos_options INTERFACE)
target_compile_definitions(numos_options INTERFACE
    NATIVE_SIM _USE_MATH_DEFINES HAVE_CONFIG_H DOUBLEVAL
    LV_CONF_INCLUDE_SIMPLE
    LV_USE_DRAW_SW_ASM=0
    LV_DRAW_SW_ASM_NONE=0
    LV_DRAW_SW_ASM_NEON=1
    LV_DRAW_SW_ASM_HELIUM=2
    LV_USE_STDLIB_MALLOC=LV_STDLIB_CLIB)
target_include_directories(numos_options INTERFACE
    src lib/giac lib/giac/src lib/libtommath "${lvgl_SOURCE_DIR}")
target_compile_options(numos_options INTERFACE
    -ffunction-sections -fdata-sections)

file(GLOB_RECURSE LVGL_SOURCES "${lvgl_SOURCE_DIR}/src/*.c")
add_library(numos_lvgl STATIC EXCLUDE_FROM_ALL ${LVGL_SOURCES})
target_compile_options(numos_lvgl PRIVATE -O2 -w)
target_link_libraries(numos_lvgl PUBLIC numos_options)

file(GLOB TOMMATH_SOURCES CONFIGURE_DEPENDS lib/libtommath/*.c)
add_library(numos_tommath STATIC EXCLUDE_FROM_ALL ${TOMMATH_SOURCES})
target_compile_options(numos_tommath PRIVATE -O1 -w)
target_link_libraries(numos_tommath PUBLIC numos_options)

file(GLOB GIAC_SOURCES CONFIGURE_DEPENDS
    lib/giac/src/*.cc lib/giac/src/*.cpp lib/giac/src/*.c)
list(FILTER GIAC_SOURCES EXCLUDE REGEX
    "/(kdisplay|k_|fx|ti|Xcas|Fl_|Graph|hist)[^/]*$|/test\\.cpp$")
add_library(numos_giac STATIC EXCLUDE_FROM_ALL ${GIAC_SOURCES})
target_compile_definitions(numos_giac PRIVATE
    GIAC_KHICAS NO_GUI GIAC_GENERIC EMBEDDED USE_GMP_REPLACEMENTS UMAP)
# The two forced headers are explained in lib/giac/extra_script.py.
target_compile_options(numos_giac PRIVATE
    -O1 -w "SHELL:-include unistd.h" "SHELL:-include libintl.h")
target_link_libraries(numos_giac PUBLIC numos_tommath)

# Rewritten on every build, but only when the commit or its state changed.
add_custom_target(numos_build_info
    COMMAND "${CMAKE_COMMAND}" "-DROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT=${PROJECT_BINARY_DIR}/generated/numos_build_info.h"
            -P "${PROJECT_SOURCE_DIR}/cmake/BuildInfo.cmake"
    BYPRODUCTS "${PROJECT_BINARY_DIR}/generated/numos_build_info.h"
    VERBATIM)

# Everything except the emulator's main(), shared with giac_contract_test.
set(EMULATOR_MAIN_SOURCES ${NUMOS_EMULATOR_SOURCES})
list(FILTER EMULATOR_MAIN_SOURCES INCLUDE REGEX "src/(hal/NativeHal|BuildInfo)\\.cpp$")
list(REMOVE_ITEM NUMOS_EMULATOR_SOURCES ${EMULATOR_MAIN_SOURCES})
add_library(numos_app OBJECT EXCLUDE_FROM_ALL ${NUMOS_EMULATOR_SOURCES})
target_link_libraries(numos_app PUBLIC numos_lvgl numos_giac SDL2::SDL2)

add_executable(numos-emulator ${EMULATOR_MAIN_SOURCES} $<TARGET_OBJECTS:numos_app>)
add_dependencies(numos-emulator numos_build_info)
target_include_directories(numos-emulator PRIVATE
    "${PROJECT_BINARY_DIR}/generated")
target_link_options(numos-emulator PRIVATE -Wl,--gc-sections)
target_link_libraries(numos-emulator PRIVATE
    numos_lvgl numos_giac SDL2::SDL2 Threads::Threads)

# The same with NeoLanguage, as emulator_pc_neo_smoke in platformio.ini.
file(GLOB NEO_SOURCES CONFIGURE_DEPENDS src/apps/Neo*.cpp)
add_executable(numos-emulator-neo EXCLUDE_FROM_ALL
    ${EMULATOR_MAIN_SOURCES} ${NEO_SOURCES} $<TARGET_OBJECTS:numos_app>)
add_dependencies(numos-emulator-neo numos_build_info)
target_compile_definitions(numos-emulator-neo PRIVATE NUMOS_NEO_APP_SMOKE=1)
target_include_directories(numos-emulator-neo PRIVATE
    "${PROJECT_BINARY_DIR}/generated")
target_link_options(numos-emulator-neo PRIVATE -Wl,--gc-sections)
target_link_libraries(numos-emulator-neo PRIVATE
    numos_lvgl numos_giac SDL2::SDL2 Threads::Threads)

# All scripts of tests/emulator, under a minute.
add_custom_target(emulator-scripts
    COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tests/emulator/run_scripts.py"
            "$<TARGET_FILE:numos-emulator>" --neo "$<TARGET_FILE:numos-emulator-neo>"
    DEPENDS numos-emulator numos-emulator-neo
    USES_TERMINAL VERBATIM)

# --- Tests of the Giac engine ----------------------------------------------
set(MATH_API_SOURCES
    src/math/api/MathApi.cpp
    src/math/api/NodeShape.cpp
    src/math/api/NumberBounds.cpp)
add_executable(giac_contract_test tests/s31/giac_contract_test.cpp)
# Giac behind the math service, as the applications will use it.
add_executable(giac_service_test
    tests/s31/giac_service_test.cpp
    src/math/giac/GiacMathEngine.cpp
    src/math/service/MathService.cpp)
# The solver against sets of roots known without Giac.
add_executable(giac_stage3_test
    tests/s31/giac_stage3_test.cpp
    src/math/giac/GiacMathEngine.cpp
    src/math/service/MathService.cpp)
foreach(test IN ITEMS giac_contract giac_service giac_stage3)
    target_sources(${test}_test PRIVATE ${MATH_API_SOURCES} $<TARGET_OBJECTS:numos_app>)
    target_compile_options(${test}_test PRIVATE -O1 -g)
    target_link_options(${test}_test PRIVATE -Wl,--gc-sections)
    target_link_libraries(${test}_test PRIVATE numos_lvgl numos_giac SDL2::SDL2 Threads::Threads)
    add_test(NAME ${test} COMMAND ${test}_test)
    set_tests_properties(${test} PROPERTIES TIMEOUT 600)
    add_dependencies(s31-tests ${test}_test)
endforeach()

# Counts the allocations of repeated calculations, so it has its own operator new.
add_executable(giac_leak_test tests/host/giac_leak_lifetime.cpp)
target_compile_options(giac_leak_test PRIVATE -O1 -g -w)
target_link_options(giac_leak_test PRIVATE -Wl,--gc-sections)
target_link_libraries(giac_leak_test PRIVATE numos_giac)
add_test(NAME giac_leak COMMAND giac_leak_test)
add_dependencies(s31-tests giac_leak_test)

# The parser with AddressSanitizer: only that sees a read of a destroyed string.
add_executable(giac_store_unit_test
    tests/host/giac_store_unit.cpp lib/giac/src/input_parser.cc)
target_compile_definitions(giac_store_unit_test PRIVATE
    GIAC_KHICAS NO_GUI GIAC_GENERIC EMBEDDED USE_GMP_REPLACEMENTS UMAP)
target_compile_options(giac_store_unit_test PRIVATE
    -O1 -g -w -fsanitize=address
    "SHELL:-include unistd.h" "SHELL:-include libintl.h")
target_link_options(giac_store_unit_test PRIVATE -fsanitize=address -Wl,--gc-sections)
target_link_libraries(giac_store_unit_test PRIVATE numos_giac)
add_test(NAME giac_store_unit COMMAND giac_store_unit_test)
# Giac keeps much of what it allocates until the program ends.
set_tests_properties(giac_store_unit PROPERTIES ENVIRONMENT ASAN_OPTIONS=detect_leaks=0)
add_dependencies(s31-tests giac_store_unit_test)
