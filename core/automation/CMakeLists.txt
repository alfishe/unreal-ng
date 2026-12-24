cmake_minimum_required(VERSION 3.12)
project(automation LANGUAGES CXX)

# Explicitly set C++20 standard
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

message(">> <${PROJECT_NAME}>")

# Set paths
get_filename_component(ROOT_DIR ../../ ABSOLUTE BASE_DIR ${CMAKE_CURRENT_SOURCE_DIR})
set (DATA_PATH ${ROOT_DIR}/data)
# unreal_warnings() for the planes below: included here too, unreal-qt and unreal-videowall add this directory from
# roots of their own
include(${ROOT_DIR}/cmake/UnrealWarnings.cmake)

option(ENABLE_AUTOMATION "Allow automation" ON)
# Define options for each automation module
option(ENABLE_LUA_AUTOMATION "Enable automation for Lua" ON)
option(ENABLE_PYTHON_AUTOMATION "Enable automation for Python" OFF)
option(ENABLE_WEBAPI_AUTOMATION "Enable automation for WebAPI" ON)
option(ENABLE_CLI_AUTOMATION "Enable automation for CLI" ON)
option(ENABLE_GDB_AUTOMATION "Enable automation for GDB RSP server (GDB TDD G1+)" ON)
option(ENABLE_DEZOG_AUTOMATION "Enable automation for DeZog (DZRP) debug server" ON)
option(ENABLE_ZESARUX_AUTOMATION "Enable automation for ZEsarUX (ZRCP) debug server" ON)
option(ENABLE_MCP_AUTOMATION "Enable automation for the MCP server (Model Context Protocol)" ON)

# Recording support - follows the root CMakeLists.txt option (single source of truth
# for the EmulatorContext/Core struct layout). Declared here so a standalone automation
# build defaults the same way as the root project; option() never overrides an existing
# root-level cache entry.
option(ENABLE_RECORDING "Enable audio/video recording support" ON)

# Recording support - follows the root CMakeLists.txt option (single source of truth
# for the EmulatorContext/Core struct layout). Declared here so a standalone automation
# build defaults the same way as the root project; option() never overrides an existing
# root-level cache entry.
option(ENABLE_RECORDING "Enable audio/video recording support" ON)

# NOTE: Python dependency checks are handled by root CMakeLists.txt via DependencyCheck.cmake

# Respect parent's ENABLE_AUTOMATION option
if (NOT ENABLE_AUTOMATION)
    set(ENABLE_LUA_AUTOMATION OFF)
    set(ENABLE_PYTHON_AUTOMATION OFF)
    set(ENABLE_WEBAPI_AUTOMATION OFF)
    set(ENABLE_CLI_AUTOMATION OFF)
    set(ENABLE_GDB_AUTOMATION OFF)
    set(ENABLE_DEZOG_AUTOMATION OFF)
    set(ENABLE_ZESARUX_AUTOMATION OFF)
    set(ENABLE_MCP_AUTOMATION OFF)
endif ()

# The ZEsarUX ZRCP server reuses the DeZog adapter; without it there is
# nothing to serve
if (ENABLE_ZESARUX_AUTOMATION AND NOT ENABLE_DEZOG_AUTOMATION)
    set(ENABLE_ZESARUX_AUTOMATION OFF)
    message(STATUS "ENABLE_ZESARUX_AUTOMATION disabled: requires ENABLE_DEZOG_AUTOMATION")
endif ()

# Add subdirectories based on automation options
if (ENABLE_LUA_AUTOMATION)
    add_subdirectory(lua)
    set(AUTOMATION_LUA_TARGET automation_lua)
endif ()

if (ENABLE_PYTHON_AUTOMATION)
    add_subdirectory(python)
    set(AUTOMATION_PYTHON_TARGET automation_python)
endif ()

if (ENABLE_WEBAPI_AUTOMATION)
    add_subdirectory(webapi)
    # webapi/CMakeLists.txt may set ENABLE_WEBAPI_AUTOMATION=OFF (e.g. missing OpenSSL)
    if (ENABLE_WEBAPI_AUTOMATION)
        set(AUTOMATION_WEBAPI_TARGET automation_webapi)
    endif ()
endif ()

# MCP server automation. Requires WebAPI: smart/router tools orchestrate the
# emulator through loopback WebAPI calls, and the drogon/jsoncpp_static
# targets only exist once the webapi subtree has been added.
if (ENABLE_MCP_AUTOMATION AND NOT ENABLE_WEBAPI_AUTOMATION)
    message(STATUS "ENABLE_MCP_AUTOMATION=ON but WebAPI is disabled — MCP automation disabled")
    set(ENABLE_MCP_AUTOMATION OFF)
endif ()
if (ENABLE_MCP_AUTOMATION)
    add_subdirectory(mcp)
    set(AUTOMATION_MCP_TARGET automation_mcp)
endif ()

if (ENABLE_CLI_AUTOMATION)
    add_subdirectory(cli)
    set(AUTOMATION_CLI_TARGET automation-cli)
endif ()

# GDB RSP server transport (GDB TDD G1)
if (ENABLE_GDB_AUTOMATION)
    add_subdirectory(gdb)
    set(AUTOMATION_GDB_TARGET automation_gdb)
endif ()

# DeZog (DZRP v2.2.0) debug server transport
if (ENABLE_DEZOG_AUTOMATION)
    add_subdirectory(dezog)
    set(AUTOMATION_DEZOG_TARGET automation_dezog)
endif ()

# ZEsarUX (ZRCP text protocol) debug server transport (shares the DeZog adapter)
if (ENABLE_ZESARUX_AUTOMATION)
    add_subdirectory(zesarux)
    set(AUTOMATION_ZESARUX_TARGET automation_zesarux)
endif ()

set (SOURCES
    automation.cpp
    automation.h
)


if (CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    message(STATUS "unrealng::core library will be built and linked from ${PROJECT_NAME}")

    add_subdirectory(${ROOT_DIR}/core/src core)

    # Put binary and configuration files to /bin subfolder
    set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
    
    add_executable(${PROJECT_NAME}
        ${SOURCES}
        automation-main.cpp
    )
    
    target_include_directories(${PROJECT_NAME} PRIVATE
        $<TARGET_PROPERTY:unrealng::core,INCLUDE_DIRECTORIES>
    )

    if (APPLE)
        target_link_directories(${PROJECT_NAME} PRIVATE /usr/lib)
        set(common_libraries iconv)
    endif (APPLE)

    if (UNIX AND NOT APPLE)
        set(common_libraries -static-libstdc++)
    endif (UNIX AND NOT APPLE)

    # Conditional pthread linking - only link if webapi is disabled. drogon/trentor adds Threads::Threads linkage
    if (NOT ENABLE_WEBAPI_AUTOMATION)
        list(APPEND common_libraries Threads::Threads)
    endif()

    # Link all automation libraries conditionally (based on their settings)
    target_link_libraries(${PROJECT_NAME}
        PRIVATE
            $<$<BOOL:${ENABLE_LUA_AUTOMATION}>:automation_lua>          # Conditional linking
            $<$<BOOL:${ENABLE_PYTHON_AUTOMATION}>:automation_python>    # Conditional linking
            $<$<BOOL:${ENABLE_WEBAPI_AUTOMATION}>:automation_webapi>    # Conditional linking
            $<$<BOOL:${ENABLE_CLI_AUTOMATION}>:automation-cli>          # Conditional linking
            $<$<BOOL:${ENABLE_GDB_AUTOMATION}>:automation_gdb>          # Conditional linking
            $<$<BOOL:${ENABLE_DEZOG_AUTOMATION}>:automation_dezog>      # Conditional linking
            $<$<BOOL:${ENABLE_ZESARUX_AUTOMATION}>:automation_zesarux>   # Conditional linking
            $<$<BOOL:${ENABLE_MCP_AUTOMATION}>:${AUTOMATION_MCP_TARGET}>  # Conditional linking

        PUBLIC
            unrealng::core
            ${common_libraries}
    )

    message("Binary: ${CMAKE_BINARY_DIR}/${PROJECT_NAME}")

    # ROMs, symbols and the MIDI bank are copied once by the shared runtime-data target (root CMakeLists.txt)
    add_dependencies(${PROJECT_NAME} runtime-data)
else ()
    # Produce static library;  Create unrealng::automation alias for the target
    add_library(${PROJECT_NAME} STATIC ${SOURCES})
    add_library(unrealng::${PROJECT_NAME} ALIAS ${PROJECT_NAME})

    target_include_directories(${PROJECT_NAME} PRIVATE
        $<TARGET_PROPERTY:unrealng::core,INCLUDE_DIRECTORIES>
    )

    # Link all automation libraries conditionally (based on their settings)
    # NOTE: Automation sublibraries are linked PUBLIC, not PRIVATE, because they contain
    # template instantiations (e.g., sol2 bindings in automation_lua) that need to be
    # visible to the final executable. With PRIVATE linkage, the linker may not pull in
    # these symbols when linking static libraries transitively.
    target_link_libraries(${PROJECT_NAME}
        PUBLIC
            $<$<BOOL:${ENABLE_CLI_AUTOMATION}>:${AUTOMATION_CLI_TARGET}>
            $<$<BOOL:${ENABLE_LUA_AUTOMATION}>:${AUTOMATION_LUA_TARGET}>
            $<$<BOOL:${ENABLE_PYTHON_AUTOMATION}>:${AUTOMATION_PYTHON_TARGET}>
            $<$<BOOL:${ENABLE_WEBAPI_AUTOMATION}>:${AUTOMATION_WEBAPI_TARGET}>
            $<$<BOOL:${ENABLE_GDB_AUTOMATION}>:${AUTOMATION_GDB_TARGET}>
            $<$<BOOL:${ENABLE_DEZOG_AUTOMATION}>:${AUTOMATION_DEZOG_TARGET}>
            $<$<BOOL:${ENABLE_ZESARUX_AUTOMATION}>:${AUTOMATION_ZESARUX_TARGET}>
            $<$<BOOL:${ENABLE_MCP_AUTOMATION}>:${AUTOMATION_MCP_TARGET}>
            unrealng::core
    )
    # The media signatures: the automation libraries link them, and an app gets their define and headers from here. An
    # app that named them itself put them on its link line before the automation libraries and again after them
    # ("ld: warning: ignoring duplicate libraries")
    if (TARGET unrealng::swsignature)
        target_link_libraries(${PROJECT_NAME} PUBLIC unrealng::swsignature)
    endif ()
endif ()

target_include_directories(${PROJECT_NAME} PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/
    ${ROOT_DIR}/core/automation
    $<$<BOOL:${ENABLE_LUA_AUTOMATION}>:${CMAKE_CURRENT_SOURCE_DIR}/lua/src>
    $<$<BOOL:${ENABLE_LUA_AUTOMATION}>:${CMAKE_CURRENT_SOURCE_DIR}/lua/lib/sol2/sol2-3.5.0/include>
    $<$<BOOL:${ENABLE_PYTHON_AUTOMATION}>:${CMAKE_CURRENT_SOURCE_DIR}/python/src>
    $<$<BOOL:${ENABLE_WEBAPI_AUTOMATION}>:${CMAKE_CURRENT_SOURCE_DIR}/webapi/src>
    $<$<BOOL:${ENABLE_CLI_AUTOMATION}>:${CMAKE_CURRENT_SOURCE_DIR}/cli/include>
    $<$<BOOL:${ENABLE_GDB_AUTOMATION}>:${CMAKE_CURRENT_SOURCE_DIR}/gdb/include>
    $<$<BOOL:${ENABLE_DEZOG_AUTOMATION}>:${CMAKE_CURRENT_SOURCE_DIR}/dezog/include>
    $<$<BOOL:${ENABLE_ZESARUX_AUTOMATION}>:${CMAKE_CURRENT_SOURCE_DIR}/zesarux/include>
    $<$<BOOL:${ENABLE_MCP_AUTOMATION}>:${CMAKE_CURRENT_SOURCE_DIR}/mcp/src>
)

# Add conditional compiler definitions for automation modules
# Both sides derive these from the same cache options, so the definitions
# automatically match the ones in unreal-qt/CMakeLists.txt.
target_compile_definitions(${PROJECT_NAME} PRIVATE
    $<$<BOOL:${ENABLE_AUTOMATION}>:ENABLE_AUTOMATION>
    $<$<BOOL:${ENABLE_LUA_AUTOMATION}>:ENABLE_LUA_AUTOMATION>
    $<$<BOOL:${ENABLE_PYTHON_AUTOMATION}>:ENABLE_PYTHON_AUTOMATION>
    $<$<BOOL:${ENABLE_WEBAPI_AUTOMATION}>:ENABLE_WEBAPI_AUTOMATION>
    $<$<BOOL:${ENABLE_CLI_AUTOMATION}>:ENABLE_CLI_AUTOMATION>
    $<$<BOOL:${ENABLE_GDB_AUTOMATION}>:ENABLE_GDB_AUTOMATION>
    $<$<BOOL:${ENABLE_DEZOG_AUTOMATION}>:ENABLE_DEZOG_AUTOMATION>
    $<$<BOOL:${ENABLE_ZESARUX_AUTOMATION}>:ENABLE_ZESARUX_AUTOMATION>
    $<$<BOOL:${ENABLE_MCP_AUTOMATION}>:ENABLE_MCP_AUTOMATION>
)

# <Diagnostics>
message(STATUS "<${PROJECT_NAME} diagnostics>")
message(STATUS "Options:")
message(STATUS "  ENABLE_AUTOMATION: ${ENABLE_AUTOMATION}")
message(STATUS "    ENABLE_LUA_AUTOMATION: ${ENABLE_LUA_AUTOMATION}")
message(STATUS "    ENABLE_PYTHON_AUTOMATION: ${ENABLE_PYTHON_AUTOMATION}")
message(STATUS "    ENABLE_CLI_AUTOMATION: ${ENABLE_CLI_AUTOMATION}")
message(STATUS "    ENABLE_WEBAPI_AUTOMATION: ${ENABLE_WEBAPI_AUTOMATION}")
message(STATUS "    ENABLE_GDB_AUTOMATION: ${ENABLE_GDB_AUTOMATION}")
message(STATUS "    ENABLE_DEZOG_AUTOMATION: ${ENABLE_DEZOG_AUTOMATION}")
message(STATUS "    ENABLE_ZESARUX_AUTOMATION: ${ENABLE_ZESARUX_AUTOMATION}")
message(STATUS "    ENABLE_MCP_AUTOMATION: ${ENABLE_MCP_AUTOMATION}")
message(STATUS "Settings:")
message(STATUS "  PROJECT_NAME:        ${PROJECT_NAME}")
message(STATUS "  SRC_DIR:             ${SRC_DIR}")
message(STATUS "  LIB_DIR:             ${LIB_DIR}")

message(STATUS "  INCLUDE_DIRECTORIES:")
get_property(include_dirs DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR} PROPERTY INCLUDE_DIRECTORIES)
foreach (dir ${include_dirs})
    message(STATUS "                       ${dir}")
endforeach ()

message(STATUS "</<${PROJECT_NAME} diagnostics>")
# </Diagnostics>

# The project's warning flags (cmake/UnrealWarnings.cmake)
unreal_warnings(${PROJECT_NAME})

message("<< <${PROJECT_NAME}>")