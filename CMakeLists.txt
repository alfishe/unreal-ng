# CMake entry point - Unified build for all unreal-ng targets
cmake_minimum_required(VERSION 3.16)

message(">> Unreal CMakeLists.txt (Unified Build)")

# ========================================
# Windows toolchain and vcpkg setup (before project())
# ========================================
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/ToolchainDetection.cmake)


# ========================================
# Build Options (Opt-in dev targets are OFF by default for fast builds)
# ========================================
# Enable tests: -DTESTS=ON -> then `ninja core-tests`
option(TESTS "Enable tests" OFF)
# Enable benchmarks: -DBENCHMARKS=ON -> then `ninja core-benchmarks`
option(BENCHMARKS "Enable benchmarks" OFF)
# Enable testclient console app: -DBUILD_TESTCLIENT=ON -> then `ninja testclient`
option(BUILD_TESTCLIENT "Build testclient console app" OFF)
option(BUILD_QT_APPS "Build Qt-based applications (unreal-qt, unreal-screen-viewer)" ON)
if (CMAKE_SYSTEM_NAME STREQUAL "iOS")
    # The iOS client (apps/ios-client) links the core through its embed library; no Qt there
    set(BUILD_QT_APPS OFF CACHE BOOL "Qt applications are not built for iOS" FORCE)
endif ()
option(UNREAL_TTD_STUDIO "Build TTD Studio (apps/ttd-studio, needs BUILD_QT_APPS); off until it lands" OFF)
option(UNREAL_BUNDLE_QT "Bundle a private Qt runtime in native Linux packages" OFF)
option(BUILD_POC "Build PoC research tools (codec comparison etc.)" OFF)
option(BUILD_ZXDLSS_TOOLS "Build the ZX DLSS algorithm module and tools (tools/verification/zxdlss)" OFF)



# Automation options (enabled by default for full builds)
option(ENABLE_AUTOMATION "Enable automation features (Lua, Python, WebAPI, CLI)" ON)
option(ENABLE_LUA_AUTOMATION "Enable Lua automation" ON)
option(ENABLE_PYTHON_AUTOMATION "Enable Python automation" OFF)
option(ENABLE_WEBAPI_AUTOMATION "Enable WebAPI automation" ON)
option(ENABLE_CLI_AUTOMATION "Enable CLI automation" ON)
option(ENABLE_GDB_AUTOMATION "Enable GDB RSP server automation (GDB TDD G1+)" ON)
option(ENABLE_DEZOG_AUTOMATION "Enable DeZog (DZRP) debug server automation" ON)
option(ENABLE_MCP_AUTOMATION "Enable MCP server automation (requires ENABLE_WEBAPI_AUTOMATION)" ON)

# Recording support (audio/video capture) - must be defined here to ensure consistent
# struct layout (EmulatorContext) across all compilation units
option(ENABLE_RECORDING "Enable audio/video recording support" ON)

# Minimum macOS version (must precede project())
include(${CMAKE_CURRENT_LIST_DIR}/cmake/MacOSDeploymentTarget.cmake)

project(unreal VERSION 1.0.0)

# -DSANITIZE=address,undefined | thread: before any target (docs/testing/sanitizers.md)
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/Sanitize.cmake)
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/Lto.cmake)
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/Linker.cmake)
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/Ccache.cmake)
# rcc writes each file's modification time into the generated qrc_*.cpp: in a new checkout (worktree, CI) all of them
# differed, ccache missed every one, and the 21 MB qrc_crtpresets.cpp compiled alone for 7 s at the end of a build from
# the cache. A fixed time makes the output depend on the contents only (QResource::lastModified() is not used)
set_property(GLOBAL PROPERTY RULE_LAUNCH_CUSTOM "\"${CMAKE_COMMAND}\" -E env QT_RCC_SOURCE_DATE_OVERRIDE=1")
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/Autogen.cmake)
# -DUNREAL_PGO=GENERATE | USE: the release workflow's profile-guided build (tools/pgo/README.md)
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/Pgo.cmake)

# Validate toolchain/dependency compatibility (MSVC+vcpkg OR MinGW+pacman)
validate_toolchain_dependencies()

# ========================================
# Build fingerprint (version / git branch / git commit / build type)
# ========================================
# Captured at CONFIGURE time and baked into core/src/emulator/buildinfo.h
# (generated copy: ${CMAKE_BINARY_DIR}/generated/emulator/buildinfo.h).
# A branch switch or new commit requires a CMake reconfigure to refresh the
# values - acceptable for a triage fingerprint (see P0-4 in
# docs/inprogress/2026-09-14-automation-triage-gaps/recommendations.md).
# Falls back to "unknown" when git is unavailable (source tarballs, minimal
# Windows environments) so builds never break on a missing VCS.
find_package(Git QUIET)

set(UNREAL_BUILD_VERSION "${PROJECT_VERSION}")

set(UNREAL_GIT_BRANCH "unknown")
set(UNREAL_GIT_COMMIT "unknown")

if (GIT_FOUND)
    execute_process(
        COMMAND ${GIT_EXECUTABLE} branch --show-current
        WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
        RESULT_VARIABLE UNREAL_GIT_BRANCH_RESULT
        OUTPUT_VARIABLE UNREAL_GIT_BRANCH
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
    )
    execute_process(
        COMMAND ${GIT_EXECUTABLE} rev-parse --short HEAD
        WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
        RESULT_VARIABLE UNREAL_GIT_COMMIT_RESULT
        OUTPUT_VARIABLE UNREAL_GIT_COMMIT
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
    )
    # Detached HEAD yields an empty --show-current: keep "unknown" rather than
    # reporting a misleading branch name. The short commit still identifies the
    # build.
    if (UNREAL_GIT_BRANCH STREQUAL "")
        set(UNREAL_GIT_BRANCH "unknown")
    endif()
    if (UNREAL_GIT_COMMIT STREQUAL "")
        set(UNREAL_GIT_COMMIT "unknown")
    endif()
endif()

# Default to Release mode. It has to come before the build type is recorded
# below: a build configured without -DCMAKE_BUILD_TYPE is a Release build and
# must say so. Multi-config generators (Visual Studio, Xcode, Ninja
# Multi-Config) pick the configuration at build time, so they get it as a
# compile definition that buildinfo.h prefers
get_property(UNREAL_MULTI_CONFIG GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
if (NOT UNREAL_MULTI_CONFIG AND NOT CMAKE_BUILD_TYPE)
	set(CMAKE_BUILD_TYPE Release)
endif ()
if (UNREAL_MULTI_CONFIG)
    set(UNREAL_BUILD_TYPE "MultiConfig")
    add_compile_definitions([[UNREAL_BUILD_CONFIG="$<CONFIG>"]])
else()
    set(UNREAL_BUILD_TYPE "${CMAKE_BUILD_TYPE}")
endif()

configure_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/core/src/emulator/buildinfo.h.in
    ${CMAKE_BINARY_DIR}/generated/emulator/buildinfo.h
    @ONLY
)

# NOTE: Python dependency checks (including MSYS2 requirements for MinGW)
# are handled by DependencyCheck.cmake via run_dependency_checks()

# ========================================
# C++ Standard Configuration (MUST be after project())
# ========================================
# Using C++20 for all compilers. MSVC requires it for designated initializers,
# and GCC/Clang benefit from additional C++20 features.
# Note: Using CACHE FORCE to ensure sub-projects don't override this.
set(CMAKE_CXX_STANDARD 20 CACHE STRING "C++ standard" FORCE)
set(CMAKE_CXX_STANDARD_REQUIRED ON CACHE BOOL "C++ standard required" FORCE)
message(STATUS "C++ Standard: C++20")

message(STATUS "CMAKE_BUILD_TYPE: ${CMAKE_BUILD_TYPE}")

# Disable modern SDK warnings about insecurity for POSIX functions
# Also define WIN32_LEAN_AND_MEAN and NOMINMAX to prevent winsock/windows.h conflicts
if (MSVC)
	# Sources and Unicode literals are UTF-8, regardless of the Windows locale.
	add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:/utf-8>")
	add_definitions(-D_CRT_SECURE_NO_WARNINGS)
	add_definitions(-DWIN32_LEAN_AND_MEAN)
	add_definitions(-DNOMINMAX)
endif (MSVC)

# ========================================
# Debug Symbols for Release Builds
# ========================================
# Generate debug symbols even in Release mode for crash analysis.
# Symbols are packaged separately and don't bloat release archives.
option(RELEASE_WITH_DEBUG_SYMBOLS "Generate debug symbols in Release builds" ON)
# How much: full (releases, profiling: the default), lines (line tables only: functions, files and lines for backtraces,
# no variables; the gate builds of tools/build/build.sh and CI), none. Measured 2026-11-28 on a cold gate build:
# gcc -g1 22 % faster than -g, the cache 4x smaller, core-tests 2.8 GB -> 0.65 GB; MSVC has no line-only form, its
# lines is none (18 % faster cold). Details: tools/build/README.md, Debug info
set(UNREAL_DEBUG_INFO "full" CACHE STRING "Debug info of Release builds: full, lines or none")
set_property(CACHE UNREAL_DEBUG_INFO PROPERTY STRINGS full lines none)
if (NOT UNREAL_DEBUG_INFO MATCHES "^(full|lines|none)$")
    message(FATAL_ERROR "UNREAL_DEBUG_INFO is full, lines or none (got '${UNREAL_DEBUG_INFO}')")
endif ()
if (NOT RELEASE_WITH_DEBUG_SYMBOLS)
    set(UNREAL_DEBUG_INFO none)
endif ()

if (CMAKE_BUILD_TYPE STREQUAL "Release" AND UNREAL_DEBUG_INFO STREQUAL "lines")
    if (MINGW OR CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        set(_unreal_lines_flag "-g1")
    elseif (CMAKE_CXX_COMPILER_ID MATCHES "Clang" AND NOT MSVC)
        set(_unreal_lines_flag "-gline-tables-only")
    endif ()
    # MSVC: no line-only form, so no debug info (no /Z7, no /DEBUG)
    if (_unreal_lines_flag)
        set(CMAKE_C_FLAGS_RELEASE "${CMAKE_C_FLAGS_RELEASE} ${_unreal_lines_flag}")
        set(CMAKE_CXX_FLAGS_RELEASE "${CMAKE_CXX_FLAGS_RELEASE} ${_unreal_lines_flag}")
        message(STATUS "Release debug info: lines (${_unreal_lines_flag})")
    else ()
        message(STATUS "Release debug info: lines (none on MSVC)")
    endif ()
elseif (CMAKE_BUILD_TYPE STREQUAL "Release" AND UNREAL_DEBUG_INFO STREQUAL "full")
    if (MSVC)
        # MSVC: Generate PDB files for Release builds
        # /Z7: complete debug info in each object (not /Zi, a PDB shared by a target's compiles: ccache cannot cache
        #      those, and parallel compiles wait on mspdbsrv for it); the link still writes the program's PDB
        # /DEBUG:FULL: Include all debug info in PDB (not /DEBUG:FASTLINK)
        # /OPT:REF,ICF: Still optimize (remove unused functions, fold identical code)
        set(CMAKE_C_FLAGS_RELEASE "${CMAKE_C_FLAGS_RELEASE} /Z7")
        set(CMAKE_CXX_FLAGS_RELEASE "${CMAKE_CXX_FLAGS_RELEASE} /Z7")
        set(CMAKE_EXE_LINKER_FLAGS_RELEASE "${CMAKE_EXE_LINKER_FLAGS_RELEASE} /DEBUG:FULL /OPT:REF /OPT:ICF")
        set(CMAKE_SHARED_LINKER_FLAGS_RELEASE "${CMAKE_SHARED_LINKER_FLAGS_RELEASE} /DEBUG:FULL /OPT:REF /OPT:ICF")
        message(STATUS "MSVC Release with PDB symbols: ENABLED")
    elseif (MINGW)
        # MinGW: DWARF line tables (-g1: functions and lines for backtraces, no variables). Full -g made core-tests.exe
        # 2.6 GB, past what Windows loads ("not a valid application for this OS platform"), 2026-10-13
        set(CMAKE_C_FLAGS_RELEASE "${CMAKE_C_FLAGS_RELEASE} -g1")
        set(CMAKE_CXX_FLAGS_RELEASE "${CMAKE_CXX_FLAGS_RELEASE} -g1")
        message(STATUS "MinGW Release with DWARF symbols: ENABLED")
    elseif (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        # GCC/Clang on Linux/macOS: Generate debug info
        set(CMAKE_C_FLAGS_RELEASE "${CMAKE_C_FLAGS_RELEASE} -g")
        set(CMAKE_CXX_FLAGS_RELEASE "${CMAKE_CXX_FLAGS_RELEASE} -g")
        message(STATUS "GCC/Clang Release with debug symbols: ENABLED")
    endif()
endif()

# Set the output directories
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)

# ========================================
# MinGW Static Linking (Windows only)
# ========================================
# This option statically links the MinGW runtime libraries (libgcc, libstdc++, libwinpthread)
# and OpenSSL into the executables, eliminating the need to distribute these DLLs.
option(MINGW_STATIC_LINKING "Statically link MinGW runtime and OpenSSL (Windows MinGW only)" OFF)

if (MINGW AND MINGW_STATIC_LINKING)
    message(STATUS "MinGW static linking: ENABLED")
    
    # Static link MinGW runtime libraries
    set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -static-libgcc -static-libstdc++")
    set(CMAKE_SHARED_LINKER_FLAGS "${CMAKE_SHARED_LINKER_FLAGS} -static-libgcc -static-libstdc++")
    
    # Static link libwinpthread
    # Note: -static links ALL libraries statically, which may cause issues with Qt
    # Instead, we link pthread statically via its specific flag
    set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -Wl,-Bstatic -lpthread -Wl,-Bdynamic")
    
    # For OpenSSL static linking, prefer static libraries
    set(OPENSSL_USE_STATIC_LIBS TRUE)
    
    message(STATUS "  - MinGW runtime: static")
    message(STATUS "  - OpenSSL: prefer static")
endif()

# ========================================
# MinGW Python Configuration (Early Discovery)
# ========================================
# We discover Python early for MinGW to ensure all components (including pybind11)
# use the same MSYS2-provided version and avoid picking up system Python.
if(MINGW AND ENABLE_PYTHON_AUTOMATION)
    message(STATUS "[Root] MinGW: Pre-configuring MSYS2 Python")

    # Don't search Windows registry, let CMake find MSYS2 Python from PATH
    set(Python3_FIND_REGISTRY NEVER)
    set(Python3_FIND_STRATEGY LOCATION)

    find_package(Python3 REQUIRED COMPONENTS Interpreter Development)

    # Get the bin directory from the Python executable path
    get_filename_component(PYTHON3_BIN_DIR "${Python3_EXECUTABLE}" DIRECTORY)
    set(PYTHON3_BIN_DIR "${PYTHON3_BIN_DIR}" CACHE PATH "Python bin directory" FORCE)

    # Extract version for DLL naming (e.g., 3.12 -> 312)
    string(REPLACE "." "" PYTHON3_VERSION_NODOT "${Python3_VERSION_MAJOR}${Python3_VERSION_MINOR}")
    set(PYTHON3_VERSION_NODOT "${PYTHON3_VERSION_NODOT}" CACHE STRING "Python version without dots" FORCE)

    message(STATUS "[Root] Found MinGW Python: ${Python3_EXECUTABLE} (${Python3_VERSION})")
    message(STATUS "[Root] Python bin dir: ${PYTHON3_BIN_DIR}")
    message(STATUS "[Root] Python version for DLL: ${PYTHON3_VERSION_NODOT}")
    
    # MinGW Debug ABI Fix: MSYS2 only provides release Python libraries.
    # In Debug builds (_DEBUG defined), Python headers enable debug reference counting
    # flags (Py_REF_DEBUG) which requires symbols like _Py_NegativeRefcount that 
    # are only in debug builds of Python. 
    # We define Py_NO_ENABLE_SHARED to avoid SOME issues, but a global define
    # to disable debug refcounting is more reliable for dynamic linking.
    add_compile_definitions($<$<CONFIG:Debug>:Py_REF_DEBUG_DISABLED>)
    
    # We also define the missing symbols as empty stubs in automation_python later
    # if they are still needed.
endif()

# MSVC: Always prefer static OpenSSL from vcpkg
if (MSVC)
    set(OPENSSL_USE_STATIC_LIBS TRUE)
    message(STATUS "MSVC: Preferring static OpenSSL")
endif()

# Include CMake helper functions
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/func.cmake)

# Include dependency checking module
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/DependencyCheck.cmake)

# Run dependency checks (provides hints for missing dependencies)
run_dependency_checks()

# ========================================
# Qt Detection (for Qt-based applications)
# ========================================
if (BUILD_QT_APPS)
    include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/QtDiscovery.cmake)
endif()

# ========================================
# zstd (embedded source; no network dependency)
# ========================================
# zstd v1.5.7 source is embedded at core/src/3rdparty/zstd/lib/ (70
# files from the official release tarball, checked into the repo). The
# add_subdirectory() call inside core/src/CMakeLists.txt compiles those
# sources directly into libzstd_static and exposes the `zstd::libzstd`
# alias target that the rest of the build links against.
#
# Why embed source instead of FetchContent / find_package(zstd REQUIRED):
# see core/src/3rdparty/zstd/README.md. Short version:
#   - No network at configure time (works on air-gapped CI).
#   - Exact code that ships is auditable in `git log` / `git blame`.
#   - No host prerequisite (`brew install zstd` not needed).
#   - TTD codec depends on zstd at the .ttd on-disk format protocol
#     level, so a known-pinned version is required.

# ========================================
# Core Library
# ========================================
message(STATUS ">>> Building core library")
if (UNREAL_FUZZ)
	set(UNREAL_DISK_FUZZ ON CACHE BOOL "" FORCE)  # one fuzz build gives the disk targets too
endif ()
add_subdirectory(core/src)

# ========================================
# Compare tools (unreal-ssim, unreal-wavcmp): the compare library without the core
# ========================================
add_subdirectory(tools/compare)

# ========================================
# Automation Library (if enabled)
# ========================================
if (ENABLE_AUTOMATION)
    message(STATUS ">>> Building automation library")
    add_subdirectory(core/automation)
endif ()

# ========================================
# unreal-runner: the Qt-free one-shot runner (apps/unreal-runner; the core only, no automation planes)
# ========================================
option(UNREAL_RUNNER "Build unreal-runner, the Qt-free one-shot runner (apps/unreal-runner)" ON)
if (UNREAL_RUNNER)
    message(STATUS ">>> Building unreal-runner")
    add_subdirectory(apps/unreal-runner)
endif ()

# ========================================
# Emulator Test Console Client
# ========================================
if (BUILD_TESTCLIENT)
    message(STATUS ">>> Building testclient")
    add_subdirectory(testclient EXCLUDE_FROM_ALL)
endif ()

# ========================================
# Qt-based Applications
# ========================================
if (BUILD_QT_APPS)
    # The GUI control plane every GUI program hosts (no link to the core)
    message(STATUS ">>> Building guicontrol + unreal-gui")
    add_subdirectory(guicontrol)

    # The WebSocket framing shared by the clients outside the core (TTD Studio, the Stream Deck companion)
    add_subdirectory(shared/websocket)

    # Before unreal-qt: its build adds core/tests, which defines unreal-ttd-studio-tests through ttdstudio_add_tests
    if (UNREAL_TTD_STUDIO)
        message(STATUS ">>> Building unreal-ttd-studio")
        add_subdirectory(apps/ttd-studio)
    endif ()

    message(STATUS ">>> Building unreal-qt")
    add_subdirectory(unreal-qt)
    
    message(STATUS ">>> Building unreal-screen-viewer")
    add_subdirectory(unreal-screen-viewer)
    
    message(STATUS ">>> Building unreal-videowall")
    add_subdirectory(unreal-videowall)
endif ()

# ========================================
# Companions (paired processes; no link to the core)
# ========================================
# On with the Qt apps: unreal-qt's supervisor starts the daemon found beside it, so every build carries one
option(UNREAL_STREAMDECK "Build the Stream Deck companion (companions/streamdeck)" ${BUILD_QT_APPS})
# A build folder configured while the default was OFF holds OFF in its cache: turned on once (an OFF given after that
# stays). CMAKE_CACHE_MAJOR_VERSION is defined only when an existing cache was loaded
if (BUILD_QT_APPS AND NOT UNREAL_STREAMDECK AND NOT DEFINED CACHE{UNREAL_STREAMDECK_DEFAULT_ON}
    AND DEFINED CACHE{CMAKE_CACHE_MAJOR_VERSION})
    message(STATUS ">>> UNREAL_STREAMDECK now defaults to ON with the Qt apps: turned on in this build folder")
    set(UNREAL_STREAMDECK ON CACHE BOOL "Build the Stream Deck companion (companions/streamdeck)" FORCE)
endif ()
set(UNREAL_STREAMDECK_DEFAULT_ON 1 CACHE INTERNAL "UNREAL_STREAMDECK's default ON applied to this build folder")
if (UNREAL_STREAMDECK AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    # hidapi's hidraw backend enumerates through libudev
    find_package(PkgConfig QUIET)
    if (PkgConfig_FOUND)
        pkg_check_modules(SD_UDEV_PROBE QUIET libudev)
    endif ()
    if (NOT SD_UDEV_PROBE_FOUND)
        message(WARNING "The Stream Deck companion is skipped: libudev not found (install libudev-dev)")
        set(UNREAL_STREAMDECK_SKIPPED ON)
    endif ()
endif ()
if (UNREAL_STREAMDECK AND NOT UNREAL_STREAMDECK_SKIPPED)
    message(STATUS ">>> Building the Stream Deck companion")
    add_subdirectory(companions/streamdeck)
    if (TARGET unreal-qt AND TARGET unreal-streamdeck)
        add_dependencies(unreal-qt unreal-streamdeck)  # `build.sh unreal-qt` refreshes the daemon its supervisor runs
    endif ()
    # data/streamdeck/catalogue.json from the action registry (tools/actioncatalogue)
    if (TARGET unrealng::core AND NOT CMAKE_CROSSCOMPILING)
        add_subdirectory(tools/actioncatalogue)
    endif ()
endif ()

# ========================================
# Debuggers (debuggers/)
# ========================================
# The Qt debugger (a window over the core in its own process, or over a running unreal-qt through its WebAPI) and the
# terminal debuggers, classic and TS-Conf (a running unreal-qt through its WebSocket). See debuggers/README.md
option(UNREAL_DEBUGGER_QT "Build the Qt debugger unreal-debugger (debuggers/qt)" ${BUILD_QT_APPS})
option(UNREAL_TUI_DEBUGGERS "Build the terminal debuggers unreal-tui-debugger[-tsconf] (debuggers/tui)" ON)
if (UNREAL_DEBUGGER_QT OR UNREAL_TUI_DEBUGGERS)
    add_subdirectory(debuggers)
endif ()

# ========================================
# Unit Tests (Opt-in)
# To build and run: cmake -DTESTS=ON ... && ninja core-tests
# ========================================
if (TESTS)
	message(STATUS ">>> Building tests")
	add_subdirectory(core/tests EXCLUDE_FROM_ALL)
endif (TESTS)

# ========================================
# libFuzzer targets of the loaders (Opt-in, clang): unreal-core-fuzz-<target> (core/tests/fuzz) and
# unreal-disk-fuzz-<target> (core/src/3rdparty/unreal-disk/tests/fuzz). Configure with
# -DSANITIZE=address,undefined,fuzzer-no-link: core/tests/fuzz/README.md
# ========================================
option(UNREAL_FUZZ "Build the libFuzzer targets of the loaders (clang)" OFF)
if (UNREAL_FUZZ)
	add_subdirectory(core/tests/fuzz)
endif (UNREAL_FUZZ)

# ========================================
# Benchmarks (Opt-in)
# To build and run: cmake -DBENCHMARKS=ON ... && ninja core-benchmarks
# ========================================
if (BENCHMARKS)
	message(STATUS ">>> Building benchmarks")
	# Prevent Google benchmark from building its own tests
	set(BENCHMARK_ENABLE_TESTING OFF)
	add_subdirectory(core/benchmarks EXCLUDE_FROM_ALL)
endif (BENCHMARKS)



# ========================================
# PoC research tools (opt-in)
# ========================================
# Off by default — these are research/diagnostic binaries, not production.
# Enable with -DBUILD_POC=ON. Each tool lives under tools/poc/<name>/.
if (BUILD_POC)
	message(STATUS ">>> Building PoC research tools")
	add_subdirectory(tools/poc)
endif (BUILD_POC)

# POC 034 (media signatures, Steam Deck P-12): the core/swsignature library over a collection; needs only the core
option(BUILD_SIGNATURE_POC "Build POC 034 signature-poc (tools/poc/034-media-signatures)" OFF)
if (BUILD_SIGNATURE_POC AND TARGET unrealng::swsignature)
	add_subdirectory(tools/poc/034-media-signatures/cpp)
endif ()

# POC 038 (TTD replay query engine): window queries replayed on headless clones; needs the core
option(BUILD_TTD_REPLAY_POC "Build POC 038 ttd-replay-poc (tools/poc/038-ttd-replay-query-engine)" OFF)
if (BUILD_TTD_REPLAY_POC AND TARGET unrealng::core)
	add_subdirectory(tools/poc/038-ttd-replay-query-engine/cpp)
endif ()

# POC 040 (TTD in-place replay profile): where today's in-place replay spends its time; needs the core
option(BUILD_TTD_INPLACE_PROFILE_POC "Build POC 040 ttd-inplace-profile (tools/poc/040-ttd-inplace-replay-profile)" OFF)
if (BUILD_TTD_INPLACE_PROFILE_POC AND TARGET unrealng::core)
	add_subdirectory(tools/poc/040-ttd-inplace-replay-profile/cpp)
endif ()

# POC 046 (CPU time profile): the profile's cost per option and its attribution against L1; needs the core
option(BUILD_PROFILE_ANALYZER_POC "Build POC 046 poc046-profile (tools/poc/046-profile-analyzer)" OFF)
if (BUILD_PROFILE_ANALYZER_POC AND TARGET unrealng::core)
	add_subdirectory(tools/poc/046-profile-analyzer/cpp)
endif ()

# POC 041 (ecat debugger): eCat3's debugger window over the core, needs the core and Qt 6 Widgets
option(BUILD_ECAT_DEBUGGER_POC "Build POC 041 ecat-debugger-poc (tools/poc/041-ecat-debugger)" OFF)
if (BUILD_ECAT_DEBUGGER_POC AND TARGET unrealng::core)
	add_subdirectory(tools/poc/041-ecat-debugger/cpp)
endif ()

# The embed library of the iOS client (apps/ios-client): the core behind a C interface for a native host app. Built
# on Apple hosts (on macOS too, so the normal builds compile it); the app itself is an Xcode project
# (apps/ios-client/scripts/build.sh)
option(UNREAL_EMBED "Build the embed library of the iOS client (apps/ios-client/embed)" ${APPLE})
if (UNREAL_EMBED)
	message(STATUS ">>> Building the embed library (apps/ios-client/embed)")
	add_subdirectory(apps/ios-client/embed)
endif ()

# Steam Deck client experiments (SDL3), built on their own: the other PoCs are not needed
# (apps/steamdeck-client/build.sh configures a steamrt4 container with this ON)
option(BUILD_STEAMDECK_POC "Build the Steam Deck client PoCs (apps/steamdeck-client, needs SDL3)" OFF)
if (BUILD_STEAMDECK_POC)
	message(STATUS ">>> Building Steam Deck client PoCs")
	add_subdirectory(apps/steamdeck-client)
endif (BUILD_STEAMDECK_POC)

# ========================================
# ZX DLSS verification tools (opt-in; the algorithms are in the core)
# ========================================
# zxdlss-render (TTD file / clip -> de-flicker algorithm -> video) and
# zxdlss-bench. Enable with -DBUILD_ZXDLSS_TOOLS=ON, then: ninja zxdlss-render
if (BUILD_ZXDLSS_TOOLS)
	message(STATUS ">>> Building ZX DLSS tools")
	add_subdirectory(tools/verification/zxdlss)
endif (BUILD_ZXDLSS_TOOLS)

# ========================================
# Summary
# ========================================
message(STATUS "")
message(STATUS "========== Unreal-NG Build Configuration ==========")
message(STATUS "  BUILD_QT_APPS:              ${BUILD_QT_APPS}")
message(STATUS "  TESTS:                      ${TESTS}")
message(STATUS "  BENCHMARKS:                 ${BENCHMARKS}")
message(STATUS "  BUILD_POC:                  ${BUILD_POC}")
message(STATUS "  ENABLE_AUTOMATION:          ${ENABLE_AUTOMATION}")
if (ENABLE_AUTOMATION)
    message(STATUS "    ENABLE_LUA_AUTOMATION:    ${ENABLE_LUA_AUTOMATION}")
    message(STATUS "    ENABLE_PYTHON_AUTOMATION: ${ENABLE_PYTHON_AUTOMATION}")
    message(STATUS "    ENABLE_WEBAPI_AUTOMATION: ${ENABLE_WEBAPI_AUTOMATION}")
    message(STATUS "    ENABLE_CLI_AUTOMATION:    ${ENABLE_CLI_AUTOMATION}")
    message(STATUS "    ENABLE_GDB_AUTOMATION:    ${ENABLE_GDB_AUTOMATION}")
    message(STATUS "    ENABLE_DEZOG_AUTOMATION:  ${ENABLE_DEZOG_AUTOMATION}")
    message(STATUS "    ENABLE_MCP_AUTOMATION:    ${ENABLE_MCP_AUTOMATION}")
endif ()
message(STATUS "====================================================")

# ========================================
# ========================================
# Combined Packaging (All Qt Apps)
# ========================================
if (BUILD_QT_APPS)
    # Shared resource paths
    set(DATA_PATH "${CMAKE_CURRENT_SOURCE_DIR}/data")
    set(CONFIGS_DIR "${DATA_PATH}/configs")
    set(SUITE_STAGING_DIR "${CMAKE_BINARY_DIR}/packages/UnrealNG-Suite")

    set(SUITE_DEPS unreal-qt unreal-screen-viewer unreal-videowall)
    if (TARGET unreal-mcp-bridge)
        list(APPEND SUITE_DEPS unreal-mcp-bridge)
    endif()
    # The Stream Deck companion (-DUNREAL_STREAMDECK=ON; docs/inprogress/2026-10-19-streamdeck-integration/packaging.md):
    # the daemon always, Stream Deck Studio when Qt built it
    if (TARGET unreal-streamdeck)
        list(APPEND SUITE_DEPS unreal-streamdeck)
    endif()
    if (TARGET unreal-streamdeck-studio)
        list(APPEND SUITE_DEPS unreal-streamdeck-studio)
    endif()
    # The debuggers (debuggers/README.md): plain executables beside unreal-qt (macOS: in UnrealNG.app/Contents/MacOS,
    # the bundle's Qt and data); the Qt one deployed with the suite's Qt, the terminal ones need none
    set(SUITE_DEBUGGERS)
    foreach (_debugger unreal-debugger unreal-tui-debugger unreal-tui-debugger-tsconf)
        if (TARGET ${_debugger})
            list(APPEND SUITE_DEBUGGERS ${_debugger})
        endif()
    endforeach()
    list(APPEND SUITE_DEPS ${SUITE_DEBUGGERS})

    # Qt's plugin targets are imported per directory: the packaging below copies the offscreen platform plugin
    # (Qt6::QOffscreenIntegrationPlugin, a Gui plugin) that windeployqt / macdeployqt leave out
    find_package(Qt6 QUIET COMPONENTS Gui)

    # macOS: Combined DMG with all apps
    if(APPLE)
        # Find macdeployqt in the Qt installation
        find_program(MACDEPLOYQT_EXECUTABLE macdeployqt
            HINTS "${QT_INSTALL_PATH}/bin" "${QT_FOUND_PATH}/bin"
            DOC "Path to macdeployqt executable"
        )

        set(MACOS_PACKAGE_COMMANDS
            # Create staging directory
            COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_BINARY_DIR}/packages"
            COMMAND ${CMAKE_COMMAND} -E remove_directory "${SUITE_STAGING_DIR}"
            COMMAND ${CMAKE_COMMAND} -E make_directory "${SUITE_STAGING_DIR}"
            
            # Copy all three app bundles using cp -a to PRESERVE symlinks (critical for Qt frameworks)
            COMMAND cp -a "${CMAKE_BINARY_DIR}/bin/unreal-qt.app" "${SUITE_STAGING_DIR}/UnrealNG.app"
            COMMAND cp -a "${CMAKE_BINARY_DIR}/bin/unreal-screen-viewer.app" "${SUITE_STAGING_DIR}/Screen Viewer.app"
            COMMAND cp -a "${CMAKE_BINARY_DIR}/bin/unreal-videowall.app" "${SUITE_STAGING_DIR}/Video Wall.app"
        )

        if(TARGET unreal-mcp-bridge)
            list(APPEND MACOS_PACKAGE_COMMANDS
                COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_BINARY_DIR}/bin/unreal-mcp-bridge" "${SUITE_STAGING_DIR}/unreal-mcp-bridge"
            )
        endif()

        # Stream Deck companion: the daemon is a helper of UnrealNG.app (Contents/MacOS, found by unreal-qt and the
        # studio in their own bundle); the studio is a nested app, Contents/Applications/Stream Deck Studio.app, that
        # shares UnrealNG.app's Qt: macdeployqt -executable= points it at ../../../../Frameworks, and the studio adds
        # UnrealNG.app/Contents/PlugIns itself (its main.cpp, through the real path). A relative link at the DMG root
        # opens it; the link keeps working when copied to /Applications beside UnrealNG.app.
        set(SUITE_MACOS_DEPLOY_EXTRA)
        set(SUITE_STUDIO_APP "${SUITE_STAGING_DIR}/UnrealNG.app/Contents/Applications/Stream Deck Studio.app")
        if(TARGET unreal-streamdeck)
            # data/streamdeck (the idle screen's theme, icons): Contents/Resources/streamdeck, found by the daemon in
            # Contents/MacOS and by the nested studio (companions/streamdeck/lib/src/datadir.cpp); beside it the test
            # software the scenarios open as "$data/..." (testsoft, testtapes, testsnapshots)
            list(APPEND MACOS_PACKAGE_COMMANDS
                COMMAND ${CMAKE_COMMAND} -E copy "${CMAKE_BINARY_DIR}/bin/unreal-streamdeck" "${SUITE_STAGING_DIR}/UnrealNG.app/Contents/MacOS/unreal-streamdeck"
                COMMAND ${CMAKE_COMMAND} -E copy_directory "${DATA_PATH}/streamdeck" "${SUITE_STAGING_DIR}/UnrealNG.app/Contents/Resources/streamdeck"
                COMMAND ${CMAKE_COMMAND} -E copy_directory "${DATA_PATH}/testsoft" "${SUITE_STAGING_DIR}/UnrealNG.app/Contents/Resources/testsoft"
                COMMAND ${CMAKE_COMMAND} -E copy_directory "${DATA_PATH}/testtapes" "${SUITE_STAGING_DIR}/UnrealNG.app/Contents/Resources/testtapes"
                COMMAND ${CMAKE_COMMAND} -E copy_directory "${DATA_PATH}/testsnapshots" "${SUITE_STAGING_DIR}/UnrealNG.app/Contents/Resources/testsnapshots"
            )
        endif()
        if(TARGET unreal-streamdeck-studio)
            list(APPEND MACOS_PACKAGE_COMMANDS
                COMMAND ${CMAKE_COMMAND} -E make_directory "${SUITE_STAGING_DIR}/UnrealNG.app/Contents/Applications"
                COMMAND cp -a "${CMAKE_BINARY_DIR}/bin/unreal-streamdeck-studio.app" "${SUITE_STUDIO_APP}"
                COMMAND ${CMAKE_COMMAND} -E create_symlink "UnrealNG.app/Contents/Applications/Stream Deck Studio.app" "${SUITE_STAGING_DIR}/Stream Deck Studio.app"
            )
            set(SUITE_MACOS_DEPLOY_EXTRA "-executable=${SUITE_STUDIO_APP}/Contents/MacOS/unreal-streamdeck-studio")
        endif()
        foreach(_debugger IN LISTS SUITE_DEBUGGERS)
            list(APPEND MACOS_PACKAGE_COMMANDS
                COMMAND ${CMAKE_COMMAND} -E copy "${CMAKE_BINARY_DIR}/bin/${_debugger}" "${SUITE_STAGING_DIR}/UnrealNG.app/Contents/MacOS/${_debugger}"
            )
        endforeach()
        if(TARGET unreal-debugger)
            list(APPEND SUITE_MACOS_DEPLOY_EXTRA "-executable=${SUITE_STAGING_DIR}/UnrealNG.app/Contents/MacOS/unreal-debugger")
        endif()

        list(APPEND MACOS_PACKAGE_COMMANDS
            # Copy shared resources into ALL app bundles
            # (unreal-qt POST_BUILD already copies to bin/unreal-qt.app, but cp -a may miss if POST_BUILD ran before copy)
            COMMAND ${CMAKE_COMMAND} -E copy_directory "${DATA_PATH}/fonts" "${SUITE_STAGING_DIR}/UnrealNG.app/Contents/Resources/fonts"
            COMMAND ${CMAKE_COMMAND} -E copy_directory "${DATA_PATH}/rom" "${SUITE_STAGING_DIR}/UnrealNG.app/Contents/Resources/rom"
            COMMAND ${CMAKE_COMMAND} -E copy_directory "${DATA_PATH}/symbols" "${SUITE_STAGING_DIR}/UnrealNG.app/Contents/Resources/symbols"
            COMMAND ${CMAKE_COMMAND} -E copy_directory "${DATA_PATH}/midi" "${SUITE_STAGING_DIR}/UnrealNG.app/Contents/Resources/midi"
            COMMAND ${CMAKE_COMMAND} -E copy_directory "${DATA_PATH}/testrom" "${SUITE_STAGING_DIR}/UnrealNG.app/Contents/Resources/rom"
            COMMAND ${CMAKE_COMMAND} -E copy_directory "${DATA_PATH}/boot" "${SUITE_STAGING_DIR}/UnrealNG.app/Contents/Resources/boot"
            COMMAND ${CMAKE_COMMAND} -E copy_directory "${CONFIGS_DIR}" "${SUITE_STAGING_DIR}/UnrealNG.app/Contents/Resources/configs"
            COMMAND ${CMAKE_COMMAND} "-DDEST=${SUITE_STAGING_DIR}/UnrealNG.app/Contents/Resources/configs" -P "${CMAKE_SOURCE_DIR}/cmake/ExtractConfigImages.cmake"
            COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/core/automation/webapi/resources/html" "${SUITE_STAGING_DIR}/UnrealNG.app/Contents/Resources/html"
            COMMAND ${CMAKE_COMMAND} -E copy_directory "${DATA_PATH}/fonts" "${SUITE_STAGING_DIR}/Screen Viewer.app/Contents/Resources/fonts"
            COMMAND ${CMAKE_COMMAND} -E copy_directory "${DATA_PATH}/rom" "${SUITE_STAGING_DIR}/Screen Viewer.app/Contents/Resources/rom"
            COMMAND ${CMAKE_COMMAND} -E copy_directory "${DATA_PATH}/symbols" "${SUITE_STAGING_DIR}/Screen Viewer.app/Contents/Resources/symbols"
            COMMAND ${CMAKE_COMMAND} -E copy_directory "${DATA_PATH}/midi" "${SUITE_STAGING_DIR}/Screen Viewer.app/Contents/Resources/midi"
            COMMAND ${CMAKE_COMMAND} -E copy_directory "${DATA_PATH}/testrom" "${SUITE_STAGING_DIR}/Screen Viewer.app/Contents/Resources/rom"
            COMMAND ${CMAKE_COMMAND} -E copy_directory "${DATA_PATH}/boot" "${SUITE_STAGING_DIR}/Screen Viewer.app/Contents/Resources/boot"
            COMMAND ${CMAKE_COMMAND} -E copy_directory "${CONFIGS_DIR}" "${SUITE_STAGING_DIR}/Screen Viewer.app/Contents/Resources/configs"
            COMMAND ${CMAKE_COMMAND} "-DDEST=${SUITE_STAGING_DIR}/Screen Viewer.app/Contents/Resources/configs" -P "${CMAKE_SOURCE_DIR}/cmake/ExtractConfigImages.cmake"
            COMMAND ${CMAKE_COMMAND} -E copy_directory "${DATA_PATH}/fonts" "${SUITE_STAGING_DIR}/Video Wall.app/Contents/Resources/fonts"
            COMMAND ${CMAKE_COMMAND} -E copy_directory "${DATA_PATH}/rom" "${SUITE_STAGING_DIR}/Video Wall.app/Contents/Resources/rom"
            COMMAND ${CMAKE_COMMAND} -E copy_directory "${DATA_PATH}/symbols" "${SUITE_STAGING_DIR}/Video Wall.app/Contents/Resources/symbols"
            COMMAND ${CMAKE_COMMAND} -E copy_directory "${DATA_PATH}/midi" "${SUITE_STAGING_DIR}/Video Wall.app/Contents/Resources/midi"
            COMMAND ${CMAKE_COMMAND} -E copy_directory "${DATA_PATH}/testrom" "${SUITE_STAGING_DIR}/Video Wall.app/Contents/Resources/rom"
            COMMAND ${CMAKE_COMMAND} -E copy_directory "${DATA_PATH}/boot" "${SUITE_STAGING_DIR}/Video Wall.app/Contents/Resources/boot"
            COMMAND ${CMAKE_COMMAND} -E copy_directory "${CONFIGS_DIR}" "${SUITE_STAGING_DIR}/Video Wall.app/Contents/Resources/configs"
            COMMAND ${CMAKE_COMMAND} "-DDEST=${SUITE_STAGING_DIR}/Video Wall.app/Contents/Resources/configs" -P "${CMAKE_SOURCE_DIR}/cmake/ExtractConfigImages.cmake"
            
            # Copy shared icon to bundles that reference it
            COMMAND ${CMAKE_COMMAND} -E copy "${CMAKE_CURRENT_SOURCE_DIR}/unreal-qt/install/macos/unreal.icns" "${SUITE_STAGING_DIR}/UnrealNG.app/Contents/Resources/unreal.icns"
            COMMAND ${CMAKE_COMMAND} -E copy "${CMAKE_CURRENT_SOURCE_DIR}/unreal-qt/install/macos/unreal.icns" "${SUITE_STAGING_DIR}/Screen Viewer.app/Contents/Resources/unreal.icns"
            COMMAND ${CMAKE_COMMAND} -E copy "${CMAKE_CURRENT_SOURCE_DIR}/unreal-videowall/install/macos/videowall.icns" "${SUITE_STAGING_DIR}/Video Wall.app/Contents/Resources/videowall.icns"

            # Scripts and AI-agent prompts for the WebAPI / MCP, next to the apps (the apps do not read them)
            COMMAND ${CMAKE_COMMAND} "-DDEST=${SUITE_STAGING_DIR}/examples" -P "${CMAKE_SOURCE_DIR}/cmake/CopyExamples.cmake"
            
            # Run macdeployqt to deploy Qt frameworks into each bundle
            # (UnrealNG.app with the nested studio's binary: one Qt for both)
            COMMAND "${MACDEPLOYQT_EXECUTABLE}" "${SUITE_STAGING_DIR}/UnrealNG.app" -always-overwrite ${SUITE_MACOS_DEPLOY_EXTRA}
            COMMAND "${MACDEPLOYQT_EXECUTABLE}" "${SUITE_STAGING_DIR}/Screen Viewer.app" -always-overwrite
            COMMAND "${MACDEPLOYQT_EXECUTABLE}" "${SUITE_STAGING_DIR}/Video Wall.app" -always-overwrite
        )
        # macdeployqt deploys cocoa only; headless runs (QT_QPA_PLATFORM=offscreen: automation, benchmarks, CI)
        # need offscreen beside it. It finds Qt through the executable's rpath (Contents/Frameworks); signed below
        if(TARGET Qt6::QOffscreenIntegrationPlugin)
            list(APPEND MACOS_PACKAGE_COMMANDS
                COMMAND ${CMAKE_COMMAND} -E copy "$<TARGET_FILE:Qt6::QOffscreenIntegrationPlugin>"
                    "${SUITE_STAGING_DIR}/UnrealNG.app/Contents/PlugIns/platforms/"
            )
        endif()

        if(TARGET unreal-streamdeck-studio)
            # Guard: no absolute (build tree / SDK) rpath left in the nested studio, the container's frameworks on its
            # rpath (macdeployqt does both today), so nothing outside the bundle can satisfy a Qt reference. Then
            # signed inside-out: the nested app before its container.
            list(APPEND MACOS_PACKAGE_COMMANDS
                COMMAND ${CMAKE_COMMAND} "-DBINARY=${SUITE_STUDIO_APP}/Contents/MacOS/unreal-streamdeck-studio" -DRPATH=@executable_path/../../../../Frameworks -P "${CMAKE_SOURCE_DIR}/cmake/MacOSNestedRPath.cmake"
                COMMAND codesign --force --options runtime --entitlements "${CMAKE_CURRENT_SOURCE_DIR}/install/macos/entitlements.plist" --sign - "${SUITE_STUDIO_APP}"
            )
        endif()
        if(TARGET unreal-streamdeck)
            list(APPEND MACOS_PACKAGE_COMMANDS
                COMMAND codesign --force --options runtime --entitlements "${CMAKE_CURRENT_SOURCE_DIR}/install/macos/entitlements.plist" --sign - "${SUITE_STAGING_DIR}/UnrealNG.app/Contents/MacOS/unreal-streamdeck"
            )
        endif()
        foreach(_debugger IN LISTS SUITE_DEBUGGERS)
            list(APPEND MACOS_PACKAGE_COMMANDS
                COMMAND codesign --force --options runtime --entitlements "${CMAKE_CURRENT_SOURCE_DIR}/install/macos/entitlements.plist" --sign - "${SUITE_STAGING_DIR}/UnrealNG.app/Contents/MacOS/${_debugger}"
            )
        endforeach()

        list(APPEND MACOS_PACKAGE_COMMANDS
            # Sign each app with hardened runtime and entitlements
            # macdeployqt doesn't support entitlements, so we sign manually after deployment
            # -f forces re-signing of already-signed frameworks
            # --options runtime enables hardened runtime (required by Gatekeeper)
            # --entitlements injects the JIT/shared-memory permissions the emulator needs
            COMMAND codesign --force --deep --options runtime --entitlements "${CMAKE_CURRENT_SOURCE_DIR}/install/macos/entitlements.plist" --sign - "${SUITE_STAGING_DIR}/UnrealNG.app"
            COMMAND codesign --force --deep --options runtime --entitlements "${CMAKE_CURRENT_SOURCE_DIR}/install/macos/entitlements.plist" --sign - "${SUITE_STAGING_DIR}/Screen Viewer.app"
            COMMAND codesign --force --deep --options runtime --entitlements "${CMAKE_CURRENT_SOURCE_DIR}/install/macos/entitlements.plist" --sign - "${SUITE_STAGING_DIR}/Video Wall.app"
        )

        if(TARGET unreal-mcp-bridge)
            list(APPEND MACOS_PACKAGE_COMMANDS
                COMMAND codesign --force --options runtime --entitlements "${CMAKE_CURRENT_SOURCE_DIR}/install/macos/entitlements.plist" --sign - "${SUITE_STAGING_DIR}/unreal-mcp-bridge"
            )
        endif()

        list(APPEND MACOS_PACKAGE_COMMANDS
            # Create combined DMG from the correctly signed staging directory
            COMMAND ${CMAKE_COMMAND} "-DVOLNAME=UnrealNG Suite" "-DSRCFOLDER=${SUITE_STAGING_DIR}" "-DDMG=${CMAKE_BINARY_DIR}/packages/UnrealNG-Suite.dmg" -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/HdiutilCreate.cmake"
        )

        add_custom_target(package_suite_macos
            ${MACOS_PACKAGE_COMMANDS}
            DEPENDS ${SUITE_DEPS}
            COMMENT "Creating combined macOS DMG with all applications (signed with entitlements)"
        )
    endif()
    
    # Windows: Combined ZIP with all apps, Qt dependencies, and shared resources
    if(WIN32)
        # Qt's SDK calls this windeployqt; some distro/toolchain builds add '6'.
        find_program(WINDEPLOYQT_EXECUTABLE NAMES windeployqt windeployqt6
            HINTS "${QT_INSTALL_PATH}/bin" "${QT_FOUND_PATH}/bin"
            DOC "Path to windeployqt executable"
        )

        set(WIN_PACKAGE_COMMANDS
            # Create staging directory
            COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_BINARY_DIR}/packages"
            COMMAND ${CMAKE_COMMAND} -E remove_directory "${SUITE_STAGING_DIR}"
            COMMAND ${CMAKE_COMMAND} -E make_directory "${SUITE_STAGING_DIR}"
            
            # Copy all executables
            COMMAND ${CMAKE_COMMAND} -E copy
                "${CMAKE_BINARY_DIR}/bin/unreal-qt.exe"
                "${SUITE_STAGING_DIR}/"
            COMMAND ${CMAKE_COMMAND} -E copy
                "${CMAKE_BINARY_DIR}/bin/unreal-screen-viewer.exe"
                "${SUITE_STAGING_DIR}/"
            COMMAND ${CMAKE_COMMAND} -E copy
                "${CMAKE_BINARY_DIR}/bin/unreal-videowall.exe"
                "${SUITE_STAGING_DIR}/"
        )

        if(TARGET unreal-mcp-bridge)
            list(APPEND WIN_PACKAGE_COMMANDS
                COMMAND ${CMAKE_COMMAND} -E copy
                    "${CMAKE_BINARY_DIR}/bin/unreal-mcp-bridge.exe"
                    "${SUITE_STAGING_DIR}/"
            )
        endif()

        # Stream Deck companion beside unreal-qt.exe, its data (streamdeck/ and the test software its scenarios open:
        # testsoft/, testtapes/, testsnapshots/) beside it; the studio shares the suite's Qt
        # DLLs (windeployqt below)
        if(TARGET unreal-streamdeck)
            list(APPEND WIN_PACKAGE_COMMANDS
                COMMAND ${CMAKE_COMMAND} -E copy
                    "${CMAKE_BINARY_DIR}/bin/unreal-streamdeck.exe"
                    "${SUITE_STAGING_DIR}/"
                COMMAND ${CMAKE_COMMAND} -E copy_directory
                    "${DATA_PATH}/streamdeck" "${SUITE_STAGING_DIR}/streamdeck"
                COMMAND ${CMAKE_COMMAND} -E copy_directory
                    "${DATA_PATH}/testsoft" "${SUITE_STAGING_DIR}/testsoft"
                COMMAND ${CMAKE_COMMAND} -E copy_directory
                    "${DATA_PATH}/testtapes" "${SUITE_STAGING_DIR}/testtapes"
                COMMAND ${CMAKE_COMMAND} -E copy_directory
                    "${DATA_PATH}/testsnapshots" "${SUITE_STAGING_DIR}/testsnapshots"
            )
        endif()
        set(_win_deploy_studio)
        if(TARGET unreal-streamdeck-studio)
            list(APPEND WIN_PACKAGE_COMMANDS
                COMMAND ${CMAKE_COMMAND} -E copy
                    "${CMAKE_BINARY_DIR}/bin/unreal-streamdeck-studio.exe"
                    "${SUITE_STAGING_DIR}/"
            )
            set(_win_deploy_studio "${SUITE_STAGING_DIR}/unreal-streamdeck-studio.exe")
        endif()
        foreach(_debugger IN LISTS SUITE_DEBUGGERS)
            list(APPEND WIN_PACKAGE_COMMANDS
                COMMAND ${CMAKE_COMMAND} -E copy
                    "${CMAKE_BINARY_DIR}/bin/${_debugger}.exe"
                    "${SUITE_STAGING_DIR}/"
            )
        endforeach()

        set(_win_deploy_runtime_options)
        if(MSVC)
            # A portable ZIP must carry the compiler runtime, including on ARM64.
            set(CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS_SKIP TRUE)
            include(InstallRequiredSystemLibraries)
            if(NOT CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS)
                message(FATAL_ERROR "MSVC redistributable DLLs were not found")
            endif()
            set(_win_deploy_runtime_options --no-compiler-runtime)
            list(APPEND WIN_PACKAGE_COMMANDS
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    ${CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS} "${SUITE_STAGING_DIR}/")
        endif()

        list(APPEND WIN_PACKAGE_COMMANDS
            # Run windeployqt on each executable to copy Qt DLLs and plugins
            COMMAND "${WINDEPLOYQT_EXECUTABLE}" "${SUITE_STAGING_DIR}/unreal-qt.exe" --no-translations ${_win_deploy_runtime_options}
            COMMAND "${WINDEPLOYQT_EXECUTABLE}" "${SUITE_STAGING_DIR}/unreal-screen-viewer.exe" --no-translations ${_win_deploy_runtime_options}
            COMMAND "${WINDEPLOYQT_EXECUTABLE}" "${SUITE_STAGING_DIR}/unreal-videowall.exe" --no-translations ${_win_deploy_runtime_options}
        )
        # windeployqt deploys qwindows only; headless runs (QT_QPA_PLATFORM=offscreen: automation, benchmarks, CI)
        # need offscreen beside it
        if(TARGET Qt6::QOffscreenIntegrationPlugin)
            list(APPEND WIN_PACKAGE_COMMANDS
                COMMAND ${CMAKE_COMMAND} -E copy "$<TARGET_FILE:Qt6::QOffscreenIntegrationPlugin>"
                    "${SUITE_STAGING_DIR}/platforms/"
            )
        endif()
        if(_win_deploy_studio)
            list(APPEND WIN_PACKAGE_COMMANDS
                COMMAND "${WINDEPLOYQT_EXECUTABLE}" "${_win_deploy_studio}" --no-translations ${_win_deploy_runtime_options}
            )
        endif()
        if(TARGET unreal-debugger)
            list(APPEND WIN_PACKAGE_COMMANDS
                COMMAND "${WINDEPLOYQT_EXECUTABLE}" "${SUITE_STAGING_DIR}/unreal-debugger.exe" --no-translations ${_win_deploy_runtime_options}
            )
        endif()
        list(APPEND WIN_PACKAGE_COMMANDS
            # Copy shared resources (only once)
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                "${DATA_PATH}/fonts" "${SUITE_STAGING_DIR}/fonts"
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                "${DATA_PATH}/rom" "${SUITE_STAGING_DIR}/rom"
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                "${DATA_PATH}/symbols" "${SUITE_STAGING_DIR}/symbols"
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                "${DATA_PATH}/midi" "${SUITE_STAGING_DIR}/midi"
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                "${DATA_PATH}/testrom" "${SUITE_STAGING_DIR}/rom"
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                "${DATA_PATH}/boot" "${SUITE_STAGING_DIR}/boot"
            # Controller profiles, device database and the on-screen keyboard pictures (FileHelper::GetResourcesPath:
            # beside the executable); the game catalogue the profiles match by signature
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                "${DATA_PATH}/controllers" "${SUITE_STAGING_DIR}/controllers"
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                "${DATA_PATH}/software" "${SUITE_STAGING_DIR}/software"
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                "${CONFIGS_DIR}" "${SUITE_STAGING_DIR}/configs"
            COMMAND ${CMAKE_COMMAND} "-DDEST=${SUITE_STAGING_DIR}/configs" -P "${CMAKE_SOURCE_DIR}/cmake/ExtractConfigImages.cmake"
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                "${CMAKE_SOURCE_DIR}/core/automation/webapi/resources/html" "${SUITE_STAGING_DIR}/resources/html"
            # Scripts and AI-agent prompts for the WebAPI / MCP
            COMMAND ${CMAKE_COMMAND} "-DDEST=${SUITE_STAGING_DIR}/examples" -P "${CMAKE_SOURCE_DIR}/cmake/CopyExamples.cmake"

            # Create ZIP archive (change to parent dir to avoid nested paths)
            COMMAND ${CMAKE_COMMAND} -E chdir "${CMAKE_BINARY_DIR}/packages"
                ${CMAKE_COMMAND} -E tar "cf"
                "UnrealNG-Suite-Windows.zip"
                "--format=zip" "--" "UnrealNG-Suite"
        )
        
        # Create base packaging target (common to all Windows toolchains)
        add_custom_target(package_suite_windows
            ${WIN_PACKAGE_COMMANDS}
            DEPENDS ${SUITE_DEPS}
            COMMENT "Creating combined Windows ZIP with all applications and Qt dependencies"
        )
        
        # MinGW-specific: Add target to copy MSYS2 runtime DLLs
        if(MINGW)
            # Get MSYS2 bin path from compiler location
            get_filename_component(MINGW_BIN_DIR "${CMAKE_CXX_COMPILER}" DIRECTORY)
            message(STATUS "MinGW bin directory for packaging: ${MINGW_BIN_DIR}")

            add_custom_target(package_mingw_runtime
                # Copy MinGW runtime DLLs
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${MINGW_BIN_DIR}/libgcc_s_seh-1.dll"
                    "${SUITE_STAGING_DIR}/"
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${MINGW_BIN_DIR}/libstdc++-6.dll"
                    "${SUITE_STAGING_DIR}/"
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${MINGW_BIN_DIR}/libwinpthread-1.dll"
                    "${SUITE_STAGING_DIR}/"
                # Any further DLLs the binaries import (e.g. OpenSSL when TLS is on)
                COMMAND ${CMAKE_COMMAND}
                    "-DSTAGING_DIR=${SUITE_STAGING_DIR}"
                    "-DMINGW_BIN_DIR=${MINGW_BIN_DIR}"
                    "-DQT_BIN_DIR=${QT_FOUND_PATH}/bin"
                    "-DBUILD_BIN_DIR=${CMAKE_BINARY_DIR}/bin"
                    -P "${CMAKE_SOURCE_DIR}/cmake/CollectMinGWDependencies.cmake"
                # Re-create ZIP with MinGW runtime DLLs included
                COMMAND ${CMAKE_COMMAND} -E remove
                    "${CMAKE_BINARY_DIR}/packages/UnrealNG-Suite-Windows.zip"
                COMMAND ${CMAKE_COMMAND} -E chdir "${CMAKE_BINARY_DIR}/packages"
                    ${CMAKE_COMMAND} -E tar "cf"
                    "UnrealNG-Suite-Windows.zip"
                    "--format=zip" "--" "UnrealNG-Suite"

                DEPENDS package_suite_windows
                COMMENT "Copying MinGW/MSYS2 runtime DLLs and re-packaging ZIP"
            )

            # Add Python DLLs copying only when Python automation is enabled
            if(ENABLE_PYTHON_AUTOMATION)
                add_custom_target(package_mingw_python
                    COMMAND ${CMAKE_COMMAND} -E copy_if_different
                        "${PYTHON3_BIN_DIR}/libpython3.dll"
                        "${SUITE_STAGING_DIR}/"
                    COMMAND ${CMAKE_COMMAND} -E copy_if_different
                        "${PYTHON3_BIN_DIR}/libpython${Python3_VERSION_MAJOR}.${Python3_VERSION_MINOR}.dll"
                        "${SUITE_STAGING_DIR}/"
                    COMMAND ${CMAKE_COMMAND} -E copy_if_different
                        "${PYTHON3_BIN_DIR}/libpython${Python3_VERSION_MAJOR}.${Python3_VERSION_MINOR}.dll"
                        "${SUITE_STAGING_DIR}/python${PYTHON3_VERSION_NODOT}.dll"
                    DEPENDS package_mingw_runtime
                    COMMENT "Copying Python DLLs for MinGW package"
                )
            endif()
        endif()
    endif()
    
    # Linux: Combined tarball with all apps and shared resources
    if(UNIX AND NOT APPLE)
        if(UNREAL_BUNDLE_QT)
            include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/LinuxPackaging.cmake)
        endif()
        set(LINUX_PACKAGE_COMMANDS
            # Create staging directory
            COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_BINARY_DIR}/packages"
            COMMAND ${CMAKE_COMMAND} -E remove_directory "${SUITE_STAGING_DIR}"
            COMMAND ${CMAKE_COMMAND} -E make_directory "${SUITE_STAGING_DIR}"
            
            # Copy all executables
            COMMAND ${CMAKE_COMMAND} -E copy
                "${CMAKE_BINARY_DIR}/bin/unreal-qt"
                "${SUITE_STAGING_DIR}/"
            COMMAND ${CMAKE_COMMAND} -E copy
                "${CMAKE_BINARY_DIR}/bin/unreal-screen-viewer"
                "${SUITE_STAGING_DIR}/"
            COMMAND ${CMAKE_COMMAND} -E copy
                "${CMAKE_BINARY_DIR}/bin/unreal-videowall"
                "${SUITE_STAGING_DIR}/"
        )

        if(TARGET unreal-mcp-bridge)
            list(APPEND LINUX_PACKAGE_COMMANDS
                COMMAND ${CMAKE_COMMAND} -E copy
                    "${CMAKE_BINARY_DIR}/bin/unreal-mcp-bridge"
                    "${SUITE_STAGING_DIR}/"
            )
        endif()

        # Stream Deck companion beside unreal-qt, its data (streamdeck/, testsoft/, testtapes/, testsnapshots/) beside it;
        # the udev rule where the DEB installs
        # it (lib/udev/rules.d: copy it to /etc/udev/rules.d for access to the deck without root).
        # tools/package-appimage.sh takes all three into the AppImage.
        if(TARGET unreal-streamdeck)
            list(APPEND LINUX_PACKAGE_COMMANDS
                COMMAND ${CMAKE_COMMAND} -E copy
                    "${CMAKE_BINARY_DIR}/bin/unreal-streamdeck"
                    "${SUITE_STAGING_DIR}/"
                COMMAND ${CMAKE_COMMAND} -E copy_directory
                    "${DATA_PATH}/streamdeck" "${SUITE_STAGING_DIR}/streamdeck"
                COMMAND ${CMAKE_COMMAND} -E copy_directory
                    "${DATA_PATH}/testsoft" "${SUITE_STAGING_DIR}/testsoft"
                COMMAND ${CMAKE_COMMAND} -E copy_directory
                    "${DATA_PATH}/testtapes" "${SUITE_STAGING_DIR}/testtapes"
                COMMAND ${CMAKE_COMMAND} -E copy_directory
                    "${DATA_PATH}/testsnapshots" "${SUITE_STAGING_DIR}/testsnapshots"
                COMMAND ${CMAKE_COMMAND} -E copy
                    "${CMAKE_SOURCE_DIR}/companions/streamdeck/linux/70-unreal-streamdeck.rules"
                    "${SUITE_STAGING_DIR}/lib/udev/rules.d/70-unreal-streamdeck.rules"
            )
        endif()
        if(TARGET unreal-streamdeck-studio)
            list(APPEND LINUX_PACKAGE_COMMANDS
                COMMAND ${CMAKE_COMMAND} -E copy
                    "${CMAKE_BINARY_DIR}/bin/unreal-streamdeck-studio"
                    "${SUITE_STAGING_DIR}/"
            )
        endif()
        foreach(_debugger IN LISTS SUITE_DEBUGGERS)
            list(APPEND LINUX_PACKAGE_COMMANDS
                COMMAND ${CMAKE_COMMAND} -E copy
                    "${CMAKE_BINARY_DIR}/bin/${_debugger}"
                    "${SUITE_STAGING_DIR}/"
            )
        endforeach()

        list(APPEND LINUX_PACKAGE_COMMANDS
            # Copy shared resources (only once)
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                "${DATA_PATH}/fonts" "${SUITE_STAGING_DIR}/fonts"
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                "${DATA_PATH}/rom" "${SUITE_STAGING_DIR}/rom"
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                "${DATA_PATH}/symbols" "${SUITE_STAGING_DIR}/symbols"
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                "${DATA_PATH}/midi" "${SUITE_STAGING_DIR}/midi"
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                "${DATA_PATH}/testrom" "${SUITE_STAGING_DIR}/rom"
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                "${DATA_PATH}/boot" "${SUITE_STAGING_DIR}/boot"
            # Controller profiles, device database and the on-screen keyboard pictures (FileHelper::GetResourcesPath:
            # beside the executable); the game catalogue the profiles match by signature
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                "${DATA_PATH}/controllers" "${SUITE_STAGING_DIR}/controllers"
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                "${DATA_PATH}/software" "${SUITE_STAGING_DIR}/software"
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                "${CONFIGS_DIR}" "${SUITE_STAGING_DIR}/configs"
            COMMAND ${CMAKE_COMMAND} "-DDEST=${SUITE_STAGING_DIR}/configs" -P "${CMAKE_SOURCE_DIR}/cmake/ExtractConfigImages.cmake"
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                "${CMAKE_SOURCE_DIR}/core/automation/webapi/resources/html" "${SUITE_STAGING_DIR}/resources/html"
            # Scripts and AI-agent prompts for the WebAPI / MCP
            COMMAND ${CMAKE_COMMAND} "-DDEST=${SUITE_STAGING_DIR}/examples" -P "${CMAKE_SOURCE_DIR}/cmake/CopyExamples.cmake"

            # Desktop integration files in XDG layout (copy share/ into ~/.local/share or /usr/share)
            COMMAND ${CMAKE_COMMAND} -E copy
                "${CMAKE_SOURCE_DIR}/unreal-qt/install/linux/unrealng.desktop"
                "${SUITE_STAGING_DIR}/share/applications/unrealng.desktop"
            COMMAND ${CMAKE_COMMAND} -E copy
                "${CMAKE_SOURCE_DIR}/unreal-videowall/install/linux/unrealng-videowall.desktop"
                "${SUITE_STAGING_DIR}/share/applications/unrealng-videowall.desktop"
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                "${CMAKE_SOURCE_DIR}/unreal-qt/install/linux/icons" "${SUITE_STAGING_DIR}/share/icons"
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                "${CMAKE_SOURCE_DIR}/unreal-videowall/install/linux/icons" "${SUITE_STAGING_DIR}/share/icons"

            # Create tarball
            COMMAND ${CMAKE_COMMAND} -E chdir "${CMAKE_BINARY_DIR}/packages"
                ${CMAKE_COMMAND} -E tar "cfz" "UnrealNG-Suite-Linux.tar.gz"
                "--" "UnrealNG-Suite"
        )

        add_custom_target(package_suite_linux
            ${LINUX_PACKAGE_COMMANDS}
            DEPENDS ${SUITE_DEPS}
            COMMENT "Creating combined Linux tarball with all applications"
        )
    endif()

    # ========================================
    # Debug Symbol Packaging (separate from release archives)
    # ========================================
    # These targets create symbol archives for crash analysis.
    # Symbols are NOT included in release archives to keep them small.
    # Enable with -DPACKAGE_SYMBOLS=ON (used for rolling snapshot builds).

    option(PACKAGE_SYMBOLS "Extract and package debug symbols separately" OFF)

    set(SYMBOLS_STAGING_DIR "${CMAKE_BINARY_DIR}/packages/symbols")
    # Executables beside the apps (bin/<name>[.exe]), symbols like the apps': the MCP bridge, the Stream Deck daemon,
    # the debuggers, and Stream Deck Studio where it is a plain executable (macOS: an app bundle, below)
    set(SYMBOL_TOOLS)
    foreach(_tool unreal-mcp-bridge unreal-streamdeck unreal-debugger unreal-tui-debugger unreal-tui-debugger-tsconf)
        if(TARGET ${_tool})
            list(APPEND SYMBOL_TOOLS ${_tool})
        endif()
    endforeach()
    if(TARGET unreal-streamdeck-studio AND NOT APPLE)
        list(APPEND SYMBOL_TOOLS unreal-streamdeck-studio)
    endif()

    if(PACKAGE_SYMBOLS AND WIN32 AND MSVC)
        set(WIN_MSVC_SYMBOL_COMMANDS
            COMMAND ${CMAKE_COMMAND} -E make_directory "${SYMBOLS_STAGING_DIR}"
            COMMAND ${CMAKE_COMMAND} -E remove_directory "${SYMBOLS_STAGING_DIR}"
            COMMAND ${CMAKE_COMMAND} -E make_directory "${SYMBOLS_STAGING_DIR}"

            # Copy PDB files for all executables
            COMMAND ${CMAKE_COMMAND} -E copy
                "${CMAKE_BINARY_DIR}/bin/unreal-qt.pdb"
                "${SYMBOLS_STAGING_DIR}/"
            COMMAND ${CMAKE_COMMAND} -E copy
                "${CMAKE_BINARY_DIR}/bin/unreal-screen-viewer.pdb"
                "${SYMBOLS_STAGING_DIR}/"
            COMMAND ${CMAKE_COMMAND} -E copy
                "${CMAKE_BINARY_DIR}/bin/unreal-videowall.pdb"
                "${SYMBOLS_STAGING_DIR}/"
        )

        foreach(_tool IN LISTS SYMBOL_TOOLS)
            list(APPEND WIN_MSVC_SYMBOL_COMMANDS
                COMMAND ${CMAKE_COMMAND} -E copy
                    "${CMAKE_BINARY_DIR}/bin/${_tool}.pdb"
                    "${SYMBOLS_STAGING_DIR}/"
            )
        endforeach()

        list(APPEND WIN_MSVC_SYMBOL_COMMANDS
            # Create symbols ZIP
            COMMAND ${CMAKE_COMMAND} -E chdir "${CMAKE_BINARY_DIR}/packages"
                ${CMAKE_COMMAND} -E tar "cf"
                "UnrealNG-Symbols-Windows-MSVC.zip"
                "--format=zip" "--" "symbols"
        )

        # MSVC: Package PDB files
        add_custom_target(package_symbols_windows
            ${WIN_MSVC_SYMBOL_COMMANDS}
            DEPENDS ${SUITE_DEPS}
            COMMENT "Packaging MSVC debug symbols (PDB files)"
        )
    endif()

    if(PACKAGE_SYMBOLS AND WIN32 AND MINGW)
        set(WIN_MINGW_SYMBOL_COMMANDS
            COMMAND ${CMAKE_COMMAND} -E make_directory "${SYMBOLS_STAGING_DIR}"
            COMMAND ${CMAKE_COMMAND} -E remove_directory "${SYMBOLS_STAGING_DIR}"
            COMMAND ${CMAKE_COMMAND} -E make_directory "${SYMBOLS_STAGING_DIR}"

            # Extract debug symbols from executables
            COMMAND objcopy --only-keep-debug
                "${CMAKE_BINARY_DIR}/bin/unreal-qt.exe"
                "${SYMBOLS_STAGING_DIR}/unreal-qt.debug"
            COMMAND objcopy --only-keep-debug
                "${CMAKE_BINARY_DIR}/bin/unreal-screen-viewer.exe"
                "${SYMBOLS_STAGING_DIR}/unreal-screen-viewer.debug"
            COMMAND objcopy --only-keep-debug
                "${CMAKE_BINARY_DIR}/bin/unreal-videowall.exe"
                "${SYMBOLS_STAGING_DIR}/unreal-videowall.debug"
        )

        foreach(_tool IN LISTS SYMBOL_TOOLS)
            list(APPEND WIN_MINGW_SYMBOL_COMMANDS
                COMMAND objcopy --only-keep-debug
                    "${CMAKE_BINARY_DIR}/bin/${_tool}.exe"
                    "${SYMBOLS_STAGING_DIR}/${_tool}.debug"
            )
        endforeach()

        list(APPEND WIN_MINGW_SYMBOL_COMMANDS
            # Strip debug info from executables (in-place)
            COMMAND strip --strip-debug --preserve-dates "${CMAKE_BINARY_DIR}/bin/unreal-qt.exe"
            COMMAND strip --strip-debug --preserve-dates "${CMAKE_BINARY_DIR}/bin/unreal-screen-viewer.exe"
            COMMAND strip --strip-debug --preserve-dates "${CMAKE_BINARY_DIR}/bin/unreal-videowall.exe"
        )

        foreach(_tool IN LISTS SYMBOL_TOOLS)
            list(APPEND WIN_MINGW_SYMBOL_COMMANDS
                COMMAND strip --strip-debug --preserve-dates "${CMAKE_BINARY_DIR}/bin/${_tool}.exe"
            )
        endforeach()

        list(APPEND WIN_MINGW_SYMBOL_COMMANDS
            # Add debug link back to executable (for addr2line to find symbols)
            COMMAND objcopy --preserve-dates --add-gnu-debuglink="${SYMBOLS_STAGING_DIR}/unreal-qt.debug"
                "${CMAKE_BINARY_DIR}/bin/unreal-qt.exe"
            COMMAND objcopy --preserve-dates --add-gnu-debuglink="${SYMBOLS_STAGING_DIR}/unreal-screen-viewer.debug"
                "${CMAKE_BINARY_DIR}/bin/unreal-screen-viewer.exe"
            COMMAND objcopy --preserve-dates --add-gnu-debuglink="${SYMBOLS_STAGING_DIR}/unreal-videowall.debug"
                "${CMAKE_BINARY_DIR}/bin/unreal-videowall.exe"
        )

        foreach(_tool IN LISTS SYMBOL_TOOLS)
            list(APPEND WIN_MINGW_SYMBOL_COMMANDS
                COMMAND objcopy --preserve-dates --add-gnu-debuglink="${SYMBOLS_STAGING_DIR}/${_tool}.debug"
                    "${CMAKE_BINARY_DIR}/bin/${_tool}.exe"
            )
        endforeach()

        list(APPEND WIN_MINGW_SYMBOL_COMMANDS
            # Create symbols ZIP
            COMMAND ${CMAKE_COMMAND} -E chdir "${CMAKE_BINARY_DIR}/packages"
                ${CMAKE_COMMAND} -E tar "cf"
                "UnrealNG-Symbols-Windows-MinGW.zip"
                "--format=zip" "--" "symbols"
        )

        # MinGW: Extract DWARF debug info and strip executables
        # The symbols are extracted BEFORE the main package target runs
        add_custom_target(package_symbols_mingw
            ${WIN_MINGW_SYMBOL_COMMANDS}
            DEPENDS ${SUITE_DEPS}
            COMMENT "Extracting MinGW debug symbols (DWARF) and stripping executables"
        )
    endif()

    if(PACKAGE_SYMBOLS AND UNIX AND NOT APPLE)
        set(LINUX_SYMBOL_COMMANDS
            COMMAND ${CMAKE_COMMAND} -E make_directory "${SYMBOLS_STAGING_DIR}"
            COMMAND ${CMAKE_COMMAND} -E remove_directory "${SYMBOLS_STAGING_DIR}"
            COMMAND ${CMAKE_COMMAND} -E make_directory "${SYMBOLS_STAGING_DIR}"

            # Extract debug symbols
            COMMAND objcopy --only-keep-debug
                "${CMAKE_BINARY_DIR}/bin/unreal-qt"
                "${SYMBOLS_STAGING_DIR}/unreal-qt.debug"
            COMMAND objcopy --only-keep-debug
                "${CMAKE_BINARY_DIR}/bin/unreal-screen-viewer"
                "${SYMBOLS_STAGING_DIR}/unreal-screen-viewer.debug"
            COMMAND objcopy --only-keep-debug
                "${CMAKE_BINARY_DIR}/bin/unreal-videowall"
                "${SYMBOLS_STAGING_DIR}/unreal-videowall.debug"
        )

        foreach(_tool IN LISTS SYMBOL_TOOLS)
            list(APPEND LINUX_SYMBOL_COMMANDS
                COMMAND objcopy --only-keep-debug
                    "${CMAKE_BINARY_DIR}/bin/${_tool}"
                    "${SYMBOLS_STAGING_DIR}/${_tool}.debug"
            )
        endforeach()

        list(APPEND LINUX_SYMBOL_COMMANDS
            # Strip executables
            COMMAND strip --strip-debug --preserve-dates "${CMAKE_BINARY_DIR}/bin/unreal-qt"
            COMMAND strip --strip-debug --preserve-dates "${CMAKE_BINARY_DIR}/bin/unreal-screen-viewer"
            COMMAND strip --strip-debug --preserve-dates "${CMAKE_BINARY_DIR}/bin/unreal-videowall"
        )

        foreach(_tool IN LISTS SYMBOL_TOOLS)
            list(APPEND LINUX_SYMBOL_COMMANDS
                COMMAND strip --strip-debug --preserve-dates "${CMAKE_BINARY_DIR}/bin/${_tool}"
            )
        endforeach()

        list(APPEND LINUX_SYMBOL_COMMANDS
            # Add debug link
            COMMAND objcopy --preserve-dates --add-gnu-debuglink="${SYMBOLS_STAGING_DIR}/unreal-qt.debug"
                "${CMAKE_BINARY_DIR}/bin/unreal-qt"
            COMMAND objcopy --preserve-dates --add-gnu-debuglink="${SYMBOLS_STAGING_DIR}/unreal-screen-viewer.debug"
                "${CMAKE_BINARY_DIR}/bin/unreal-screen-viewer"
            COMMAND objcopy --preserve-dates --add-gnu-debuglink="${SYMBOLS_STAGING_DIR}/unreal-videowall.debug"
                "${CMAKE_BINARY_DIR}/bin/unreal-videowall"
        )

        foreach(_tool IN LISTS SYMBOL_TOOLS)
            list(APPEND LINUX_SYMBOL_COMMANDS
                COMMAND objcopy --preserve-dates --add-gnu-debuglink="${SYMBOLS_STAGING_DIR}/${_tool}.debug"
                    "${CMAKE_BINARY_DIR}/bin/${_tool}"
            )
        endforeach()

        list(APPEND LINUX_SYMBOL_COMMANDS
            # Create symbols tarball
            COMMAND ${CMAKE_COMMAND} -E tar "cfz"
                "${CMAKE_BINARY_DIR}/packages/UnrealNG-Symbols-Linux.tar.gz"
                "--" "${SYMBOLS_STAGING_DIR}"
        )

        # Linux: Extract debug info and strip executables
        add_custom_target(package_symbols_linux
            ${LINUX_SYMBOL_COMMANDS}
            DEPENDS ${SUITE_DEPS}
            COMMENT "Extracting Linux debug symbols and stripping executables"
        )
    endif()

    if(PACKAGE_SYMBOLS AND APPLE)
        set(MACOS_SYMBOL_COMMANDS
            COMMAND ${CMAKE_COMMAND} -E make_directory "${SYMBOLS_STAGING_DIR}"
            COMMAND ${CMAKE_COMMAND} -E remove_directory "${SYMBOLS_STAGING_DIR}"
            COMMAND ${CMAKE_COMMAND} -E make_directory "${SYMBOLS_STAGING_DIR}"

            # Generate dSYM bundles for each app
            COMMAND dsymutil "${CMAKE_BINARY_DIR}/bin/unreal-qt.app/Contents/MacOS/unreal-qt"
                -o "${SYMBOLS_STAGING_DIR}/unreal-qt.dSYM"
            COMMAND dsymutil "${CMAKE_BINARY_DIR}/bin/unreal-screen-viewer.app/Contents/MacOS/unreal-screen-viewer"
                -o "${SYMBOLS_STAGING_DIR}/unreal-screen-viewer.dSYM"
            COMMAND dsymutil "${CMAKE_BINARY_DIR}/bin/unreal-videowall.app/Contents/MacOS/unreal-videowall"
                -o "${SYMBOLS_STAGING_DIR}/unreal-videowall.dSYM"
        )

        foreach(_tool IN LISTS SYMBOL_TOOLS)
            list(APPEND MACOS_SYMBOL_COMMANDS
                COMMAND dsymutil "${CMAKE_BINARY_DIR}/bin/${_tool}"
                    -o "${SYMBOLS_STAGING_DIR}/${_tool}.dSYM"
            )
        endforeach()
        set(_studio_binary "${CMAKE_BINARY_DIR}/bin/unreal-streamdeck-studio.app/Contents/MacOS/unreal-streamdeck-studio")
        if(TARGET unreal-streamdeck-studio)
            list(APPEND MACOS_SYMBOL_COMMANDS
                COMMAND dsymutil "${_studio_binary}" -o "${SYMBOLS_STAGING_DIR}/unreal-streamdeck-studio.dSYM"
            )
        endif()

        list(APPEND MACOS_SYMBOL_COMMANDS
            # Strip executables in app bundles
            COMMAND strip -S "${CMAKE_BINARY_DIR}/bin/unreal-qt.app/Contents/MacOS/unreal-qt"
            COMMAND strip -S "${CMAKE_BINARY_DIR}/bin/unreal-screen-viewer.app/Contents/MacOS/unreal-screen-viewer"
            COMMAND strip -S "${CMAKE_BINARY_DIR}/bin/unreal-videowall.app/Contents/MacOS/unreal-videowall"
        )

        foreach(_tool IN LISTS SYMBOL_TOOLS)
            list(APPEND MACOS_SYMBOL_COMMANDS
                COMMAND strip -S "${CMAKE_BINARY_DIR}/bin/${_tool}"
            )
        endforeach()
        if(TARGET unreal-streamdeck-studio)
            list(APPEND MACOS_SYMBOL_COMMANDS
                COMMAND strip -S "${_studio_binary}"
            )
        endif()

        list(APPEND MACOS_SYMBOL_COMMANDS
            # Create symbols tarball (tar preserves dSYM bundle structure better than zip)
            COMMAND ${CMAKE_COMMAND} -E tar "cfz"
                "${CMAKE_BINARY_DIR}/packages/UnrealNG-Symbols-macOS.tar.gz"
                "--" "${SYMBOLS_STAGING_DIR}"
        )

        # macOS: Generate dSYM bundles
        add_custom_target(package_symbols_macos
            ${MACOS_SYMBOL_COMMANDS}
            DEPENDS ${SUITE_DEPS}
            COMMENT "Generating macOS dSYM bundles and stripping executables"
        )
    endif()
endif()
