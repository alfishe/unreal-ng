# Build fingerprint (version / git branch / git commit / build type), generated at configure time into
# ${CMAKE_BINARY_DIR}/generated/emulator/buildinfo.h from core/src/emulator/buildinfo.h.in.
#
# Every CMake root includes it: the root CMakeLists.txt, and unreal-qt/ and unreal-videowall/ when they are configured
# on their own (CI's build-linux configures unreal-qt/): core and automation include buildinfo.h, so a root without it
# does not build. The caller sets UNREAL_BUILD_VERSION first (default 1.0.0, the root project's version).
#
# A branch switch or a new commit needs a reconfigure to refresh the values - acceptable for a triage fingerprint
# (P0-4 in docs/inprogress/2026-09-14-automation-triage-gaps/recommendations.md). Without git (a source tarball, a
# minimal Windows environment) branch and commit say "unknown": a missing VCS never breaks the build.

if (NOT DEFINED UNREAL_BUILD_VERSION OR UNREAL_BUILD_VERSION STREQUAL "")
    set(UNREAL_BUILD_VERSION "1.0.0")
endif ()

find_package(Git QUIET)

set(UNREAL_GIT_BRANCH "unknown")
set(UNREAL_GIT_COMMIT "unknown")

if (GIT_FOUND)
    execute_process(
        COMMAND ${GIT_EXECUTABLE} branch --show-current
        WORKING_DIRECTORY ${CMAKE_CURRENT_LIST_DIR}/..
        OUTPUT_VARIABLE UNREAL_GIT_BRANCH
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
    )
    execute_process(
        COMMAND ${GIT_EXECUTABLE} rev-parse --short HEAD
        WORKING_DIRECTORY ${CMAKE_CURRENT_LIST_DIR}/..
        OUTPUT_VARIABLE UNREAL_GIT_COMMIT
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
    )
    # Detached HEAD yields an empty --show-current: keep "unknown" rather than a misleading branch name; the short
    # commit still identifies the build
    if (UNREAL_GIT_BRANCH STREQUAL "")
        set(UNREAL_GIT_BRANCH "unknown")
    endif ()
    if (UNREAL_GIT_COMMIT STREQUAL "")
        set(UNREAL_GIT_COMMIT "unknown")
    endif ()
endif ()

# Default to Release. It has to come before the build type is recorded: a build configured without
# -DCMAKE_BUILD_TYPE is a Release build and must say so. Multi-config generators (Visual Studio, Xcode, Ninja
# Multi-Config) pick the configuration at build time, so they get it as a compile definition that buildinfo.h prefers
get_property(UNREAL_MULTI_CONFIG GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
if (NOT UNREAL_MULTI_CONFIG AND NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif ()
if (UNREAL_MULTI_CONFIG)
    set(UNREAL_BUILD_TYPE "MultiConfig")
    add_compile_definitions([[UNREAL_BUILD_CONFIG="$<CONFIG>"]])
else ()
    set(UNREAL_BUILD_TYPE "${CMAKE_BUILD_TYPE}")
endif ()

configure_file(
    ${CMAKE_CURRENT_LIST_DIR}/../core/src/emulator/buildinfo.h.in
    ${CMAKE_BINARY_DIR}/generated/emulator/buildinfo.h
    @ONLY
)
