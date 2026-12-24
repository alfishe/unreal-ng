# CLI Automation Module
project(automation-cli LANGUAGES CXX)

# Recording support - follows the root CMakeLists.txt option (single source of truth
# for the EmulatorContext/Core struct layout). Declared here so a standalone cli
# build defaults the same way as the root project; option() never overrides an
# existing root-level cache entry.
option(ENABLE_RECORDING "Enable audio/video recording support" ON)

# Get root directory
get_filename_component(ROOT_DIR "${CMAKE_CURRENT_LIST_DIR}/../../../" ABSOLUTE)

# Add source files
set(SOURCES
    src/automation-cli.cpp
    src/cli-processor.cpp
    src/commands/cli-processor-instance.cpp
    src/commands/cli-processor-action.cpp
    src/commands/cli-processor-gui.cpp
    src/commands/cli-processor-watch.cpp
    src/commands/cli-processor-recent.cpp
    src/commands/cli-processor-surface.cpp
    src/commands/cli-processor-streamdeck.cpp
    src/commands/cli-processor-monitor.cpp
    src/commands/cli-processor-debug.cpp
    src/commands/cli-processor-asm.cpp
    src/commands/cli-processor-signature.cpp
    src/commands/cli-processor-breakpoint.cpp
    src/commands/cli-processor-cardcpu.cpp
    src/commands/cli-processor-memory.cpp
    src/commands/cli-processor-analyzer.cpp
    src/commands/cli-processor-analyzer-mgr.cpp
    src/commands/cli-processor-settings.cpp
    src/commands/cli-processor-tape.cpp
    src/commands/cli-processor-disk.cpp
    src/commands/cli-processor-media.cpp
    src/commands/cli-processor-slots.cpp
    src/commands/cli-processor-history.cpp
    src/commands/cli-processor-controllers.cpp
    src/commands/cli-processor-multisound.cpp
    src/commands/cli-processor-cdaudio.cpp
    src/commands/cli-processor-snapshot.cpp
    src/commands/cli-processor-rzx.cpp
    src/commands/cli-processor-state.cpp
    src/commands/cli-processor-gs.cpp
    src/commands/cli-processor-gs-analysis.cpp
    src/commands/cli-processor-rtc.cpp
    src/commands/cli-processor-romflash.cpp
    src/commands/cli-processor-isa.cpp
    src/commands/cli-processor-network.cpp
    src/commands/cli-processor-ttd.cpp
    src/commands/cli-processor-pace.cpp
    src/commands/cli-processor-companion.cpp
    src/handlers/python-handler.cpp
    src/handlers/lua-handler.cpp
    src/commands/cli-processor-capture.cpp
    src/commands/cli-processor-profiler.cpp
    src/commands/cli-processor-porttrace.cpp
    src/commands/cli-processor-vdac2.cpp
    src/commands/cli-processor-vdac4.cpp
    src/commands/cli-processor-bus.cpp
    src/commands/cli-processor-keyboard.cpp
    src/commands/cli-processor-mouse.cpp
    src/commands/cli-processor-joystick.cpp
    src/commands/cli-processor-analysis.cpp
    src/commands/cli-processor-jobs.cpp
)

# Create the library
# Find Python3 for pybind11 headers
if (ENABLE_PYTHON_AUTOMATION)
    find_package(Python3 COMPONENTS Development)
endif()
add_library(${PROJECT_NAME} STATIC ${SOURCES})


# Set include directories
target_include_directories(${PROJECT_NAME} PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/lib
    ${ROOT_DIR}/core/src  # For core headers
    ${ROOT_DIR}/core/src/3rdparty/unreal-disk/include  # core headers include the disk model
    ${CMAKE_BINARY_DIR}/generated  # emulator/buildinfo.h (CLI status build fingerprint)
    ${ROOT_DIR}/core/automation  # For automation/automation.h
    $<$<BOOL:${ENABLE_LUA_AUTOMATION}>:${ROOT_DIR}/core/automation/lua/src>
    $<$<BOOL:${ENABLE_LUA_AUTOMATION}>:${ROOT_DIR}/core/automation/lua/lib/sol2/sol2-3.5.0/include>
    $<$<BOOL:${ENABLE_LUA_AUTOMATION}>:${ROOT_DIR}/core/automation/lua/lib/lua/lua-5.4.7/src>
    $<$<BOOL:${ENABLE_PYTHON_AUTOMATION}>:${ROOT_DIR}/core/automation/python/src>
    $<$<BOOL:${ENABLE_PYTHON_AUTOMATION}>:${ROOT_DIR}/core/automation/python/3rdparty/pybind11/include>
    $<$<BOOL:${ENABLE_PYTHON_AUTOMATION}>:${Python3_INCLUDE_DIRS}>
    $<$<BOOL:${ENABLE_WEBAPI_AUTOMATION}>:${ROOT_DIR}/core/automation/webapi/src>
)

# Add conditional compiler definitions for automation modules
target_compile_definitions(${PROJECT_NAME} PRIVATE
    $<$<BOOL:${ENABLE_LUA_AUTOMATION}>:ENABLE_LUA_AUTOMATION>
    $<$<BOOL:${ENABLE_PYTHON_AUTOMATION}>:ENABLE_PYTHON_AUTOMATION>
    $<$<BOOL:${ENABLE_WEBAPI_AUTOMATION}>:ENABLE_WEBAPI_AUTOMATION>
    $<$<BOOL:${ENABLE_CLI_AUTOMATION}>:ENABLE_CLI_AUTOMATION>
)

# Core layout consistency (prevents ODR violation):
# ENABLE_RECORDING changes the layout of core classes (EmulatorContext, Core).
# This target compiles core headers directly without linking unrealng::core,
# so it does not inherit the PUBLIC define from core/src/CMakeLists.txt.
# Without it, member offsets diverge between translation units (e.g. CLI reads
# pRecordingManager where it expects pDebugManager).
# The recording/src include is required for recordingmanager.h pulled in by
# emulator/cpu/core.h when recording is enabled.
if (ENABLE_RECORDING)
    target_compile_definitions(${PROJECT_NAME} PRIVATE ENABLE_RECORDING)
    target_include_directories(${PROJECT_NAME} PRIVATE ${ROOT_DIR}/core/recording/src)
endif()

# The host controller verbs (HostInputControl in core/controllers): the define, the headers and the link order
if (TARGET unrealng::controllers)
    target_link_libraries(${PROJECT_NAME} PRIVATE unrealng::controllers)
endif()

# The media signatures (SignatureControl in core/swsignature): the define, the headers and the link order
if (TARGET unrealng::swsignature)
    target_link_libraries(${PROJECT_NAME} PRIVATE unrealng::swsignature)
endif()

# Suppress deprecated-declarations warning for pybind11 (uses deprecated _Py_fopen_obj in Python 3.14)
if (ENABLE_PYTHON_AUTOMATION)
    if (CMAKE_CXX_COMPILER_ID STREQUAL "GNU" OR CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        target_compile_options(${PROJECT_NAME} PRIVATE -Wno-deprecated-declarations)
    endif()
endif()


# Install the library
install(TARGETS ${PROJECT_NAME}
    ARCHIVE DESTINATION lib
    LIBRARY DESTINATION lib
    RUNTIME DESTINATION bin
)

# Install headers
install(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/include/
    DESTINATION include/automation/cli
    FILES_MATCHING PATTERN "*.h"
)

# Make sure the library is built with the same C++ standard
# C++ standard is inherited from root CMakeLists.txt (C++20)
set_target_properties(${PROJECT_NAME} PROPERTIES
    CXX_STANDARD_REQUIRED ON
)

# Set output directory
set_target_properties(${PROJECT_NAME} PROPERTIES
    ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib
    LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin
)

# Note: core library is linked by the parent project (unreal-qt)
# Static libraries should only use headers, not link dependencies.
#
# EXCEPTION: zstd::libzstd is linked here because core's ttd_compression.h
# (pulled in by the TTD headers, e.g. ttd_codec_page_store.h)
# #includes <zstd.h>, and we use core/src via raw include paths rather than
# target_link_libraries(unrealng::core). zstd::libzstd is an INTERFACE
# IMPORTED target so this does NOT add any link output to automation-cli; it
# only propagates zstd's include directory to this target's compilation.
target_link_libraries(${PROJECT_NAME} PRIVATE zstd::libzstd)

# Link against Winsock on Windows
if (WIN32)
    target_link_libraries(${PROJECT_NAME} PRIVATE ws2_32)
endif ()

# Install the library
install(TARGETS automation-cli
    ARCHIVE DESTINATION lib
    LIBRARY DESTINATION lib
    RUNTIME DESTINATION bin
)

# Install headers
install(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/include/
    DESTINATION include/automation/cli
    FILES_MATCHING PATTERN "*.h"
)


# The project's warning flags (cmake/UnrealWarnings.cmake)
unreal_warnings(${PROJECT_NAME})

# <Diagnostics>
message(STATUS "<${PROJECT_NAME} diagnostics>")
message(STATUS "  PROJECT_NAME: ${PROJECT_NAME}")
message(STATUS "  ROOT_DIR: ${ROOT_DIR}")
message(STATUS "  INCLUDE_DIRECTORIES:")
get_property(include_dirs DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR} PROPERTY INCLUDE_DIRECTORIES)
foreach (dir ${include_dirs})
    message(STATUS "                       ${dir}")
endforeach ()

message(STATUS "</${PROJECT_NAME} diagnostics>")
# </Diagnostics>