# SPDX-License-Identifier: GPL-3.0-or-later
# Writes the build identity header that src/BuildInfo.cpp includes.
# Usage: cmake -DROOT=<repository> -DOUTPUT=<header> -P BuildInfo.cmake
execute_process(COMMAND git rev-parse HEAD
    WORKING_DIRECTORY "${ROOT}" OUTPUT_VARIABLE commit
    OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
execute_process(COMMAND git status --porcelain
    WORKING_DIRECTORY "${ROOT}" OUTPUT_VARIABLE changes
    OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
if(NOT commit)
    set(commit unknown)
endif()
string(SUBSTRING "${commit}" 0 7 short)
set(dirty 0)
set(id "${short}")
if(changes)
    set(dirty 1)
    string(APPEND id "-dirty")
endif()
file(CONFIGURE OUTPUT "${OUTPUT}" @ONLY CONTENT [[
#pragma once
#define NUMOS_BUILD_COMMIT "@commit@"
#define NUMOS_BUILD_COMMIT_SHORT "@short@"
#define NUMOS_BUILD_DIRTY @dirty@
#define NUMOS_BUILD_ID "@id@"
#define NUMOS_BUILD_ENVIRONMENT "emulator-cmake"
]])
