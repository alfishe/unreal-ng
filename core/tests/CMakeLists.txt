cmake_minimum_required(VERSION 3.16.0)

message(">> core/tests CMakeLists.txt")

# Project named 'core-tests' on C++
project(core-tests LANGUAGES CXX)

# A standalone configure of the tests takes -DSANITIZE too (inside the tree the root applied it already)
if (CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    include(${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/Sanitize.cmake)
endif ()

# C++ standard - MUST match the rest of the project (C++20) to avoid ABI mismatch
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Set output directories to match root CMakeLists.txt
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)

# Root directory
get_filename_component(ROOT_DIR ../../ ABSOLUTE BASE_DIR ${CMAKE_CURRENT_SOURCE_DIR})

# Include CMake helper functions file
include(${ROOT_DIR}/cmake/func.cmake)

# Recording support (audio/video capture)
option(ENABLE_RECORDING "Enable audio/video recording support" ON)

# Automation (must match root CMakeLists.txt; in a unified build the root's
# cached values win). Tests for an automation module are compiled only when
# the module itself is: same master switch and same per-module flags as
# core/automation/CMakeLists.txt
option(ENABLE_AUTOMATION "Enable automation features (Lua, Python, WebAPI, CLI)" ON)
option(ENABLE_CLI_AUTOMATION "Enable CLI automation" ON)
option(ENABLE_WEBAPI_AUTOMATION "Enable WebAPI automation" ON)
option(ENABLE_MCP_AUTOMATION "Enable MCP server automation (requires ENABLE_WEBAPI_AUTOMATION)" ON)
option(ENABLE_GDB_AUTOMATION "Enable GDB RSP server automation" ON)
option(ENABLE_DEZOG_AUTOMATION "Enable DeZog (DZRP) debug server automation" ON)
if (NOT ENABLE_AUTOMATION)
    set(ENABLE_CLI_AUTOMATION OFF)
    set(ENABLE_WEBAPI_AUTOMATION OFF)
    set(ENABLE_MCP_AUTOMATION OFF)
    set(ENABLE_GDB_AUTOMATION OFF)
    set(ENABLE_DEZOG_AUTOMATION OFF)
    set(ENABLE_ZESARUX_AUTOMATION OFF)
endif ()
# GDB tests link the automation_gdb library: only when it was built
# (a standalone core/tests configure never builds core/automation)
if (ENABLE_GDB_AUTOMATION AND NOT TARGET automation_gdb)
    set(ENABLE_GDB_AUTOMATION OFF)
endif ()
# Lua interpreter tests link the automation_lua library: only when it was built
if (TARGET automation_lua)
    set(LUA_AUTOMATION_TESTS ON)
else ()
    set(LUA_AUTOMATION_TESTS OFF)
endif ()

# Set paths
set(CORE_DIR ${ROOT_DIR}/core/src)
set(TESTS_DIR ${ROOT_DIR}/core/tests)
set(GOOGLETEST_DIR ${ROOT_DIR}/lib/googletest)
message("CORE_DIR:${CORE_DIR}")
message("TESTS_DIR:${TESTS_DIR}")
message("GOOGLETEST_DIR:${GOOGLETEST_DIR}")

# Set include files search paths
include_directories(
    ${TESTS_DIR}
    ${CORE_DIR}
    ${CMAKE_BINARY_DIR}/generated                                   # emulator/buildinfo.h (test-side copy of core include)
    ${ROOT_DIR}/core/automation/dezog/include                    # DZRP protocol / adapter unit tests
    ${ROOT_DIR}/core/automation/zesarux/include                   # ZRCP (ZEsarUX text protocol) unit tests
    ${ROOT_DIR}/core/automation/cli/include                       # platform-sockets.h (header-only) for dzrpserver.cpp
)
# GoogleTest is vendored: a SYSTEM include, so its templates say nothing about the types a test compares
# (gcc 15 warned -Wsign-compare inside gtest.h for every EXPECT_EQ(unsigned, int))
include_directories(SYSTEM
    ${GOOGLETEST_DIR}/googletest                                  # To serve src/gtest-internal-inl.h include
    ${GOOGLETEST_DIR}/googletest/include
)

# Add recording library include path if enabled
if (ENABLE_RECORDING)
    include_directories(${ROOT_DIR}/core/recording/src)
endif()

# Add GDB automation include path if enabled
if (ENABLE_GDB_AUTOMATION)
    include_directories(${ROOT_DIR}/core/automation/gdb/include)
endif()

# MinGW CMake doesn't build gtest - make it explicitly
if (WIN32 AND NOT MSVC)
    set (GOOGLETEST_FILES
        ${GOOGLETEST_DIR}/googletest/src/gtest.cc
        ${GOOGLETEST_DIR}/googletest/src/gtest-assertion-result.cc
        ${GOOGLETEST_DIR}/googletest/src/gtest-death-test.cc
        ${GOOGLETEST_DIR}/googletest/src/gtest-filepath.cc
        ${GOOGLETEST_DIR}/googletest/src/gtest-matchers.cc
        ${GOOGLETEST_DIR}/googletest/src/gtest-port.cc
        ${GOOGLETEST_DIR}/googletest/src/gtest-printers.cc
        ${GOOGLETEST_DIR}/googletest/src/gtest-test-part.cc
        ${GOOGLETEST_DIR}/googletest/src/gtest-typed-test.cc
        ${GOOGLETEST_DIR}/googletest/src/gtest-internal-inl.h
    )
    # As targets, so the other test executables (unreal-disk-tests, unreal-asm-tests, the HUD and Qt tests) link
    # the same GoogleTest
    if (NOT TARGET gtest)
        add_library(gtest STATIC ${GOOGLETEST_FILES})
        target_include_directories(gtest PUBLIC ${GOOGLETEST_DIR}/googletest/include PRIVATE ${GOOGLETEST_DIR}/googletest)
        add_library(gtest_main STATIC ${GOOGLETEST_DIR}/googletest/src/gtest_main.cc)
        target_link_libraries(gtest_main PUBLIC gtest)
    endif()
    set(GOOGLETEST_FILES)
else (WIN32 AND NOT MSVC)
    # Compile GoogleTest to <binary>/googletest subfolder (skip if already defined)
    if (NOT TARGET gtest)
        add_subdirectory(${GOOGLETEST_DIR} ${CMAKE_CURRENT_BINARY_DIR}/googletest)
    endif()
endif (WIN32 AND NOT MSVC)

# Check if we're being included from the top CMakeLists.txt
if (CMAKE_SOURCE_DIR STREQUAL PROJECT_SOURCE_DIR)
    # We're being built directly, so build core first
    add_subdirectory(${CORE_DIR} core)
    # Build recording library if enabled (core/src already adds it - guard against duplicate target)
    if (ENABLE_RECORDING AND NOT TARGET unrealng::recording)
        add_subdirectory(${ROOT_DIR}/core/recording recording)
    endif()
else()
    # I am called from other project with add_subdirectory()
    # So skip /src/core dependency build
endif()

# Compile all *.cpp files both from core/src and core/tests folders
file (GLOB_RECURSE TEST_CPP_FILES ${TESTS_DIR}/*.cpp)
EXCLUDE_FILES_FROM_DIR_IN_LIST("${TEST_CPP_FILES}" "/build/" FALSE OUTVAR TEST_CPP_FILES)      # Exclude /tests/build folder
EXCLUDE_FILES_FROM_DIR_IN_LIST("${TEST_CPP_FILES}" "/CMakeFiles/" FALSE OUTVAR TEST_CPP_FILES) # Exclude /CMakeFile autogenerated files
# fuzz/: the libFuzzer targets' entry (fuzzone.cpp), which loaders/fuzzreplay_test.cpp runs the saved inputs through,
# and the floppy controller driver (fdcfuzz.cpp) of the long-tier WD1793 / uPD765 fuzzes. fuzzer.cpp is the libFuzzer
# executables' own (fuzz/CMakeLists.txt)
list(FILTER TEST_CPP_FILES EXCLUDE REGEX "/fuzz/fuzzer\\.cpp$")

# Exclude recording tests if recording is disabled
if (NOT ENABLE_RECORDING)
    EXCLUDE_FILES_FROM_DIR_IN_LIST("${TEST_CPP_FILES}" "/recording/" FALSE OUTVAR TEST_CPP_FILES)
endif()

# The controllers library's tests follow its option (core/tests/emulator/io/controllers is the core's own)
if (NOT ENABLE_CONTROLLERS)
    EXCLUDE_FILES_FROM_DIR_IN_LIST("${TEST_CPP_FILES}" "/tests/controllers/" FALSE OUTVAR TEST_CPP_FILES)
endif()

# The signature library's tests follow its option
if (NOT TARGET unrealng::swsignature)
    EXCLUDE_FILES_FROM_DIR_IN_LIST("${TEST_CPP_FILES}" "/tests/swsignature/" FALSE OUTVAR TEST_CPP_FILES)
endif()

# CLI tests (header-only CLI helpers) follow the CLI module
if (NOT ENABLE_CLI_AUTOMATION)
    EXCLUDE_FILES_FROM_DIR_IN_LIST("${TEST_CPP_FILES}" "/automation/cli-" FALSE OUTVAR TEST_CPP_FILES)
endif()

# Exclude GDB tests if GDB automation is disabled
if (NOT ENABLE_GDB_AUTOMATION)
    EXCLUDE_FILES_FROM_DIR_IN_LIST("${TEST_CPP_FILES}" "/gdb/" FALSE OUTVAR TEST_CPP_FILES)
endif()

if (NOT LUA_AUTOMATION_TESTS)
    EXCLUDE_FILES_FROM_DIR_IN_LIST("${TEST_CPP_FILES}" "/automation/lua/" FALSE OUTVAR TEST_CPP_FILES)
endif()

# DZRP (DeZog) unit tests: the suite files are globbed in via TEST_CPP_FILES.
# The protocol layer, TCP server and the emulator-bound debug adapter are
# compiled in directly (core sources are already part of this binary), so no
# linking of the automation_dezog library is required. Follows the same
# ENABLE_DEZOG_AUTOMATION option as the rest of the tree.
if (ENABLE_DEZOG_AUTOMATION)
    list(APPEND TEST_CPP_FILES
        ${ROOT_DIR}/core/automation/dezog/src/dzrpprotocol.cpp
        ${ROOT_DIR}/core/automation/dezog/src/dzrpserver.cpp
        ${ROOT_DIR}/core/automation/dezog/src/dezogcondition.cpp
        ${ROOT_DIR}/core/automation/dezog/src/dezogdebugadapter.cpp
        ${ROOT_DIR}/core/automation/dezog/src/automation-dezog.cpp
    )
else ()
    EXCLUDE_FILES_FROM_DIR_IN_LIST("${TEST_CPP_FILES}" "/automation/dezog/" FALSE OUTVAR TEST_CPP_FILES)
endif ()

# ZEsarUX ZRCP unit tests: same pattern as the DZRP block above (sources
# compiled in directly; suite files arrive via TEST_CPP_FILES glob). Depends
# on automation_dezog (second DezogDebugAdapter instance).
if (NOT ENABLE_DEZOG_AUTOMATION)
    set(ENABLE_ZESARUX_AUTOMATION OFF)
endif ()
option(ENABLE_ZESARUX_AUTOMATION "Enable ZEsarUX (ZRCP) debug server automation" ${ENABLE_ZESARUX_AUTOMATION})
if (ENABLE_ZESARUX_AUTOMATION)
    list(APPEND TEST_CPP_FILES
        ${ROOT_DIR}/core/automation/zesarux/src/zrcpserver.cpp
        ${ROOT_DIR}/core/automation/zesarux/src/zesaruxcondition.cpp
        ${ROOT_DIR}/core/automation/zesarux/src/automation-zesarux.cpp
    )
else ()
    EXCLUDE_FILES_FROM_DIR_IN_LIST("${TEST_CPP_FILES}" "/automation/zesarux/" FALSE OUTVAR TEST_CPP_FILES)
endif ()

# MCP automation tests exercise the drogon-free MCP layer (automation_mcp_core: dispatcher, tools, router, resources,
# target resolver) and the WebAPI hubs (automation_webapi_hubs). Both libraries exist when the unified build added
# core/automation (WebAPI + MCP enabled) before this directory. Otherwise the tests/automation folder is excluded.
if (ENABLE_WEBAPI_AUTOMATION AND ENABLE_MCP_AUTOMATION AND TARGET automation_mcp_core AND TARGET automation_webapi_hubs)
    set(MCP_TESTS_AVAILABLE TRUE)
else()
    set(MCP_TESTS_AVAILABLE FALSE)
    # The suites sit flat in tests/automation as mcp-*.cpp
    EXCLUDE_FILES_FROM_DIR_IN_LIST("${TEST_CPP_FILES}" "/automation/mcp-" FALSE OUTVAR TEST_CPP_FILES)
    # WebAPI helper tests (header-only jsoncpp helpers) share the jsoncpp requirement
    EXCLUDE_FILES_FROM_DIR_IN_LIST("${TEST_CPP_FILES}" "/automation/webapi/" FALSE OUTVAR TEST_CPP_FILES)
endif()

set (SOURCES "${CORE_CPP_FILES};${TEST_CPP_FILES};${GOOGLETEST_FILES}")
message("TESTS:${TEST_CPP_FILES}")
message("SOURCES:${SOURCES}")

# Create test executable only if not already defined (prevents duplicates in unified builds)
if (NOT TARGET ${PROJECT_NAME})
    # Compile tests into executable (EXCLUDE_FROM_ALL so tests are opt-in and not built by default)
    add_executable(${PROJECT_NAME} EXCLUDE_FROM_ALL ${SOURCES})
    set_target_properties(${PROJECT_NAME} PROPERTIES AUTOMOC OFF)

    # gcc 15 (MinGW): googletest's ParameterizedTestFactory<T> holds a parameter of the test's own type, which tests keep
    # in an anonymous namespace; the class template lives in a googletest header, so gcc says "has a field whose type uses
    # the anonymous namespace" for every TEST_P. A test binary has one definition of each: nothing to fix
    if (CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        target_compile_options(${PROJECT_NAME} PRIVATE -Wno-subobject-linkage)
    endif ()

    # gcc on x86-64, Release: the test sources (core/tests/*) build at -Og, the code they test stays at -O3 (the core
    # library and the DeZog / ZEsarUX sources compiled in above). A test source parses googletest and the emulator
    # headers (a median of 266k preprocessed lines) and gcc spent a third of its time optimizing that; the tests run no
    # slower without it. x86-64 only: on arm64 -O3 fuses a * b + c into one FMA and -Og does not, so a test that
    # computes a reference with a header's code (FilterDecimator's design in TsfmGain_Test) differs from the core's
    # in the last bits; x86-64 has no FMA without -mfma. tools/build/README.md, "Test sources at -Og".
    # -DUNREAL_TESTS_OG=OFF builds them like the rest
    option(UNREAL_TESTS_OG "gcc on x86-64: build the core/tests sources at -Og (the code they test stays -O3)" ON)
    if (UNREAL_TESTS_OG AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$")
        set(_unreal_test_sources ${TEST_CPP_FILES})
        list(FILTER _unreal_test_sources INCLUDE REGEX "^${TESTS_DIR}/")
        set_source_files_properties(${_unreal_test_sources} PROPERTIES COMPILE_OPTIONS "$<$<CONFIG:Release>:-Og>")
    endif ()

    # The project's warning level on the test sources (core/tests/*) only: the core sources and the DeZog / ZEsarUX
    # sources compiled in above are built at it in their own libraries, googletest keeps its own.
    # docs/guidelines/cross-platform-compatibility.md#warning-levels
    include(${ROOT_DIR}/cmake/UnrealWarnings.cmake)
    set(_unreal_warn_sources ${TEST_CPP_FILES})
    list(FILTER _unreal_warn_sources INCLUDE REGEX "^${TESTS_DIR}/")
    set_property(SOURCE ${_unreal_warn_sources} APPEND PROPERTY COMPILE_OPTIONS ${UNREAL_WARNINGS})

    # Declare _ALWAYS_USE_LOGGING for compiler
    target_compile_definitions(${PROJECT_NAME} PRIVATE _ALWAYS_USE_LOGGING)

    # Declare _DEBUG symbol for compiler
    if (CMAKE_BUILD_TYPE MATCHES Debug)
        message(STATUS "CMAKE_BUILD_TYPE:${CMAKE_BUILD_TYPE} - defining '_DEBUG'")
        target_compile_definitions(${PROJECT_NAME} PRIVATE _DEBUG)
    endif (CMAKE_BUILD_TYPE MATCHES Debug)

    # Enable test wrappers in code
    target_compile_definitions(${PROJECT_NAME} PRIVATE _CODE_UNDER_TEST)

    # MCP automation: the drogon-free MCP layer and the WebAPI hubs come as the libraries the server links
    # (automation_mcp_core, automation_webapi_hubs), not compiled here a second time. Plain signature (no keyword) to
    # match the existing target_link_libraries call below; listed before core, whose symbols they use
    if (MCP_TESTS_AVAILABLE)
        target_include_directories(${PROJECT_NAME} PRIVATE ${ROOT_DIR}/core/automation/webapi/src)
        target_link_libraries(${PROJECT_NAME} automation_mcp_core automation_webapi_hubs)
    endif()

    # 'pch.h' is our precompiled header
    #target_precompile_headers(${PROJECT_NAME} PRIVATE ${TESTS_DIR}/pch.h)

    target_link_directories(${PROJECT_NAME} PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/googletest)

    # All standard libraries required
    if (WIN32 AND MSVC)
        set(common_libraries gtest)
    endif (WIN32 AND MSVC)

    if (WIN32 AND MINGW)
        # Link all as static. libiconv outside --whole-archive: libwinpthread and libiconv both carry a VERSION resource,
        # and with both forced in ld reported ".rsrc merge failure: duplicate leaf: type: 10 (VERSION)"
        set_target_properties(${PROJECT_NAME} PROPERTIES LINK_FLAGS "-static-libgcc -static-libstdc++ -Wl,-Bstatic,--whole-archive -lwinpthread -Wl,--no-whole-archive -liconv")

        set(common_libraries shlwapi ws2_32 gtest)
    endif (WIN32 AND MINGW)

    if (UNIX AND NOT APPLE)
        set(CMAKE_CXX_FLAGS " -static-libstdc++")
        set(common_libraries -static-libstdc++ pthread gtest)
    endif (UNIX AND NOT APPLE)

    if (APPLE)
        target_link_directories(${PROJECT_NAME} PRIVATE /usr/lib)
        set(common_libraries pthread iconv gtest)
    endif (APPLE)

    # opl4: core sources (incl. the MoonSound device) are compiled directly
    # into this binary, not taken from the core archive — they need opl4's
    # include path and symbols here. The UNREALNG_HAVE_OPL4 gate arrives via
    # core's PUBLIC compile definition. sam2695 likewise: the MIDI line (core/src/emulator/sound/midi)
    # and its tests include the library's public header. The automation libraries come before core: automation_gdb
    # links core itself, placed after core it repeats core and its libraries ("ld: warning: ignoring duplicate libraries").
    target_link_libraries(${PROJECT_NAME}
        ${common_libraries}
        $<$<BOOL:${ENABLE_GDB_AUTOMATION}>:automation_gdb>
        $<$<BOOL:${LUA_AUTOMATION_TESTS}>:automation_lua>
        $<$<TARGET_EXISTS:swsignature>:swsignature>
        core
        $<$<BOOL:${ENABLE_RECORDING}>:recording>
        opl4
        sam2695
        ultrags
        $<$<BOOL:${ENABLE_VDAC2}>:eve::emu>
    )

    # The host TLS tests run a loopback TLS server of their own (core/src/common/network/hosttls.h) with the same
    # vendored Mbed TLS as the core
    if (UNREAL_HOST_TLS AND TARGET unreal_mbedtls)
        target_link_libraries(${PROJECT_NAME} unreal_mbedtls)
        target_compile_definitions(${PROJECT_NAME} PRIVATE UNREAL_TEST_TLS=1)
    endif()

    # Define ENABLE_GDB_AUTOMATION for compile-time guards
    if (ENABLE_GDB_AUTOMATION)
        target_compile_definitions(${PROJECT_NAME} PRIVATE ENABLE_GDB_AUTOMATION)
    endif()

    # Enable CTest for Google Test discovery. PRE_TEST: the list is made when ctest runs, not after every link. As a
    # POST_BUILD step (the default) its script took 37 s of the 42 s relink of core-tests on macOS (14k tests,
    # 2026-11-27), on every build that touched a test; the test runs (test.sh, test-parallel) do not use ctest
    enable_testing()
    include(GoogleTest)
    if (CMAKE_VERSION VERSION_GREATER_EQUAL 3.18)
        gtest_discover_tests(${PROJECT_NAME} DISCOVERY_MODE PRE_TEST)
    else ()
        gtest_discover_tests(${PROJECT_NAME})
    endif ()

    # Parallel test execution target
    # Uses GTest sharding; shard count auto-detects from the logical CPU
    # count (~3x on 4 cores, ~7x on 16P+4E Apple Silicon)
    # Usage: cmake --build build --target test-parallel
    # The other test programs run beside the core-tests shards (run-tests-parallel --with / --with-sharded): run one
    # after the other before the shards they took 9 of 22.6 s on macOS, 30 of 56 s on Linux, 25-28 of ~50 s on
    # Windows (2026-11-29). The front end's Qt tests (unreal-qt/tests/qt, offscreen platform; when the unreal-qt build
    # defines them, it sets UNREAL_QT_FRONTEND_TESTS) in GoogleTest shards: one process took 18-24 s on Linux and
    # Windows
    set(SIDE_TEST_TARGETS)
    set(SIDE_ONE)
    set(SIDE_SHARDED)
    if(UNREAL_QT_FRONTEND_TESTS)
        list(APPEND SIDE_SHARDED $<TARGET_FILE:unreal-qt-tests>)
        list(APPEND SIDE_TEST_TARGETS unreal-qt-tests)
    endif()
    # The unreal-asm library's own tests (core/src/3rdparty/unreal-asm). The library defines the target once gtest
    # exists (created above in this file)
    if(COMMAND unrealasm_add_tests)
        unrealasm_add_tests()
    endif()
    if(TARGET unreal-asm-tests)
        list(APPEND SIDE_ONE $<TARGET_FILE:unreal-asm-tests>)
        list(APPEND SIDE_TEST_TARGETS unreal-asm-tests)
    endif()
    # The same for unreal-disk (core/src/3rdparty/unreal-disk): the disk model, format drivers, TR-DOS file system
    if(COMMAND unrealdisk_add_tests)
        unrealdisk_add_tests()
    endif()
    if(TARGET unreal-disk-tests)
        list(APPEND SIDE_ONE $<TARGET_FILE:unreal-disk-tests>)
        list(APPEND SIDE_TEST_TARGETS unreal-disk-tests)
    endif()
    # TTD Studio's model and views (apps/ttd-studio/tests, offscreen platform)
    if(COMMAND ttdstudio_add_tests)
        ttdstudio_add_tests()
    endif()
    if(TARGET unreal-ttd-studio-tests)
        list(APPEND SIDE_ONE $<TARGET_FILE:unreal-ttd-studio-tests>)
        list(APPEND SIDE_TEST_TARGETS unreal-ttd-studio-tests)
    endif()
    # unreal-runner's options, output policy and end-to-end runs (apps/unreal-runner/tests)
    if(COMMAND unrealrunner_add_tests)
        unrealrunner_add_tests()
    endif()
    if(TARGET unreal-runner-tests)
        list(APPEND SIDE_ONE $<TARGET_FILE:unreal-runner-tests>)
        list(APPEND SIDE_TEST_TARGETS unreal-runner-tests)
    endif()
    if(UNIX)
        set(SIDE_ARGS)
        foreach(bin IN LISTS SIDE_ONE)
            list(APPEND SIDE_ARGS --with ${bin})
        endforeach()
        foreach(bin IN LISTS SIDE_SHARDED)
            list(APPEND SIDE_ARGS --with-sharded ${bin})
        endforeach()
        add_custom_target(test-parallel
            COMMAND ${ROOT_DIR}/scripts/run-tests-parallel.sh ${SIDE_ARGS} $<TARGET_FILE:${PROJECT_NAME}>
            DEPENDS ${PROJECT_NAME} ${SIDE_TEST_TARGETS}
            WORKING_DIRECTORY ${CMAKE_RUNTIME_OUTPUT_DIRECTORY}
            COMMENT "Running tests with auto-detected GTest sharding"
            VERBATIM
        )
    elseif(WIN32)
        # powershell -File passes one string per parameter: the programs comma-separated
        set(SIDE_ARGS)
        if(SIDE_ONE)
            list(JOIN SIDE_ONE "," SIDE_ONE_ARG)
            list(APPEND SIDE_ARGS "-With:${SIDE_ONE_ARG}")
        endif()
        if(SIDE_SHARDED)
            list(JOIN SIDE_SHARDED "," SIDE_SHARDED_ARG)
            list(APPEND SIDE_ARGS "-WithSharded:${SIDE_SHARDED_ARG}")
        endif()
        add_custom_target(test-parallel
            COMMAND powershell -ExecutionPolicy Bypass -File ${ROOT_DIR}/scripts/run-tests-parallel.ps1 -Binary $<TARGET_FILE:${PROJECT_NAME}>
                ${SIDE_ARGS}
            DEPENDS ${PROJECT_NAME} ${SIDE_TEST_TARGETS}
            WORKING_DIRECTORY ${CMAKE_RUNTIME_OUTPUT_DIRECTORY}
            COMMENT "Running tests with auto-detected GTest sharding"
            VERBATIM
        )
    endif()

    # Define data paths
    set(DATA_PATH "${ROOT_DIR}/data")

    # Configs, ROMs etc. come from the shared runtime-data target (root CMakeLists.txt)
    add_dependencies(${PROJECT_NAME} runtime-data)
    add_custom_command(
        TARGET ${PROJECT_NAME} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${ROOT_DIR}/testdata" "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/testdata"
        COMMENT "Copying runtime resource files to output directory"
    )
endif()
