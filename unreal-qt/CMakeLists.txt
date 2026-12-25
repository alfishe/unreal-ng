cmake_minimum_required(VERSION 3.16.0)

message(">> unreal-qt CMakeLists.txt")

# Project named 'unreal-qt' on C++
# Minimum macOS version (must precede project(); shared with the root build)
include(${CMAKE_CURRENT_LIST_DIR}/../cmake/MacOSDeploymentTarget.cmake)

project(unreal-qt LANGUAGES CXX)

# -DSANITIZE=address,undefined | thread: before any target (docs/testing/sanitizers.md)
include(${CMAKE_CURRENT_LIST_DIR}/../cmake/Sanitize.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/../cmake/Lto.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/../cmake/Linker.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/../cmake/Ccache.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/../cmake/Autogen.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/../cmake/Pgo.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/../cmake/UnrealWarnings.cmake)

# Automation options follow the root CMakeLists.txt (single source of truth).
# option() never overrides an existing cache entry: in a root-level build the values
# chosen there (including -D overrides) are inherited unchanged; in a standalone
# unreal-qt build the defaults below apply.
option(ENABLE_AUTOMATION "Enable automation features (Lua, Python, WebAPI)" ON)
option(ENABLE_LUA_AUTOMATION "Enable Lua automation" ON)
option(ENABLE_PYTHON_AUTOMATION "Enable Python automation" OFF)
option(ENABLE_WEBAPI_AUTOMATION "Enable WebAPI automation" ON)
option(ENABLE_CLI_AUTOMATION "Enable CLI automation" ON)
# GDB RSP server automation is OFF by default - the stub does not exist yet (GDB TDD G1).
# Pass -DENABLE_GDB_AUTOMATION=ON at configure time once it lands.
option(ENABLE_GDB_AUTOMATION "Enable GDB RSP server automation" OFF)
option(ENABLE_DEZOG_AUTOMATION "Enable DeZog (DZRP) debug server automation" ON)
option(ENABLE_ZESARUX_AUTOMATION "Enable ZEsarUX (ZRCP) debug server automation" ON)
# MCP server automation shares the WebAPI drogon app; effective only when WebAPI is on
option(ENABLE_MCP_AUTOMATION "Enable MCP server automation (requires WebAPI)" ON)
# The screen's test hooks (UNREAL_TEST_GPU_HANG, UNREAL_TEST_PRESENT_FAIL: a GPU hung on purpose, a presenter failing),
# for the recovery tests: in test builds, never in a release package (TESTS=OFF)
option(UNREAL_TEST_HOOKS "Compile the screen's test hooks into unreal-qt" ${TESTS})

# Recording support (audio/video capture)
# Use option() instead of set(FORCE) so that command-line -DENABLE_RECORDING=OFF is respected
option(ENABLE_RECORDING "Enable audio/video recording support" ON)

# Set C++ standard (C++20 required)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if (CMAKE_VERSION VERSION_LESS "3.7.0")
    set(CMAKE_INCLUDE_CURRENT_DIR ON)
endif ()

# Set paths
get_filename_component(ROOT_DIR ../ ABSOLUTE BASE_DIR ${CMAKE_CURRENT_SOURCE_DIR})
set (SOURCE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/src)

# Include CMake helper functions file
include(${ROOT_DIR}/cmake/func.cmake)

# Build fingerprint (version / git branch / git commit / build type), generated
# to ${CMAKE_BINARY_DIR}/generated/emulator/buildinfo.h. The root CMakeLists.txt
# does the same thing for a root-level build; this standalone copy is needed
# because CI (and any dev who runs `cmake -B build` from inside unreal-qt/)
# never executes the root CMakeLists.txt, so its configure_file() never runs.
if (CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    find_package(Git QUIET)

    # unreal-qt's own project() call carries no VERSION; match the root
    # CMakeLists.txt's project(unreal VERSION 1.0.0) for a standalone build.
    set(UNREAL_BUILD_VERSION "1.0.0")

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
        if (UNREAL_GIT_BRANCH STREQUAL "")
            set(UNREAL_GIT_BRANCH "unknown")
        endif()
        if (UNREAL_GIT_COMMIT STREQUAL "")
            set(UNREAL_GIT_COMMIT "unknown")
        endif()
    endif()

    # Same rule as the root CMakeLists.txt: the Release default below has to
    # be in place before the build type is recorded, and multi-config
    # generators get the configuration at build time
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
        ${ROOT_DIR}/core/src/emulator/buildinfo.h.in
        ${CMAKE_BINARY_DIR}/generated/emulator/buildinfo.h
        @ONLY
    )
endif ()

# Add core library if not already defined by parent build
if (NOT TARGET unrealng::core)
    add_subdirectory("${ROOT_DIR}/core/src" core)
endif()

# Add automation if enabled (skip if target already exists from parent build)
if (ENABLE_AUTOMATION)
    if (NOT TARGET unrealng::automation)
        add_subdirectory("${ROOT_DIR}/core/automation" automation)
    endif()
    set(INCLUDE_AUTOMATION True)
endif ()

# Add recording library if enabled (skip if target already exists from parent build).
# Linking: core links unrealng::recording PUBLIC under the same option, so this
# app inherits it - no direct link needed here (a direct one duplicated the
# library on the link line: "ld: warning: ignoring duplicate libraries").
if (ENABLE_RECORDING)
    if (NOT TARGET unrealng::recording)
        add_subdirectory("${ROOT_DIR}/core/recording" recording)
    endif()
endif ()

# Use the same discovery rules in suite and standalone builds.
include(${ROOT_DIR}/cmake/QtDiscovery.cmake)

# Qt specific settings
find_package(Qt6 REQUIRED)
find_package(Qt6 COMPONENTS Gui REQUIRED)
find_package(Qt6 COMPONENTS Multimedia REQUIRED)
find_package(Qt6 COMPONENTS Widgets REQUIRED)
find_package(Qt6 COMPONENTS Svg REQUIRED)  # Toolbar icons (SVG icon engine must be deployed)
find_package(Qt6 COMPONENTS Core5Compat REQUIRED)  # Log viewer uses QtCore5Compat headers
find_package(Qt6 COMPONENTS OpenGL REQUIRED)
find_package(Qt6 COMPONENTS OpenGLWidgets REQUIRED)
if (WIN32)
    find_package(OpenGL REQUIRED)
endif()

# Enable CTest for test discovery (inherited from core/tests)
enable_testing()
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC OFF)
set(CMAKE_AUTOUIC OFF)
set(CMAKE_AUTOUIC_SEARCH_PATHS ${SOURCE_DIR}/ui)
add_definitions( ${QT_DEFINITIONS} )
include_directories( ${CMAKE_BINARY_DIR} )

# Default to Release mode
if (NOT CMAKE_BUILD_TYPE)
    set (CMAKE_BUILD_TYPE Release)
endif ()

# Resolve base paths for Core library and Data
get_filename_component(CORE_LIBRARY_PATH
    "${CMAKE_CURRENT_LIST_DIR}/../core"
    ABSOLUTE
)
message("CORE_LIBRARY_PATH: ${CORE_LIBRARY_PATH}")
get_filename_component(DATA_PATH
    "${CMAKE_CURRENT_LIST_DIR}/../data"
    ABSOLUTE
)
message("DATA_PATH: ${DATA_PATH}")

# Set include paths for compiler
include_directories(
    ${SOURCE_DIR}/
    ${SOURCE_DIR}/hud/core
    ${SOURCE_DIR}/hud/qt
    ${SOURCE_DIR}/3rdparty/QHexView-5.0
)

# Build all dependency libraries
add_subdirectory("3rdparty/QHexView-5.0")

# QHexView sets CXX_STANDARD 11 internally (bumped to 17 by Qt6). On MSVC 14.29 (VS2019),
# Qt 6.9's qtmochelpers.h fails to compile in C++17 mode (lambda-captured variable not
# resolved after decltype(...)::template expression — MSVC conformance bug in C++17 mode).
# C++20 mode has the correct behavior, so override QHexView to match the project standard.
set_target_properties(QHexView PROPERTIES CXX_STANDARD 20)

# unreal-qt-tests (defined below) joins the full test run: core/tests' test-parallel runs it
set(UNREAL_QT_FRONTEND_TESTS ON)
if (TESTS AND NOT TARGET core-tests)
    add_subdirectory("${ROOT_DIR}/core/tests" tests)
endif()


# All sources in /src and subfolders will be compiled
file (GLOB_RECURSE CPP_FILES ${SOURCE_DIR}/*.cpp)
if (APPLE)
    # Objective-C++ sources (AppKit access, e.g. display refresh rate / VRR range)
    enable_language(OBJCXX)
    file (GLOB_RECURSE MM_FILES ${SOURCE_DIR}/*.mm)
    list(APPEND CPP_FILES ${MM_FILES})
    # The Metal presenter holds Metal / AppKit objects in members and blocks: ARC owns them (the other .mm files are
    # manual reference counting)
    set_source_files_properties(${SOURCE_DIR}/platform/macos/metalpresenter.mm PROPERTIES COMPILE_OPTIONS -fobjc-arc)
endif ()
EXCLUDE_FILES_FROM_DIR_IN_LIST("${CPP_FILES}" "/build/" FALSE OUTVAR CPP_FILES) # Exclude /build folder
EXCLUDE_FILES_FROM_DIR_IN_LIST("${CPP_FILES}" "/CMakeFiles/" FALSE OUTVAR CPP_FILES) # Exclude /CMakeFile autogenerated files

# Linux-only sources (Steam Deck Game Mode)
if (NOT (UNIX AND NOT APPLE))
    list(FILTER CPP_FILES EXCLUDE REGEX ".*/src/platform/linux/.*")
endif()

# Exclude recording widgets if recording is disabled
if (NOT ENABLE_RECORDING)
    list(FILTER CPP_FILES EXCLUDE REGEX ".*videorecordingwidget\\.cpp$")
    list(FILTER CPP_FILES EXCLUDE REGEX ".*multitrackdialog\\.cpp$")
    list(FILTER CPP_FILES EXCLUDE REGEX ".*/widgets/recordingwidget\\.cpp$")
    list(FILTER CPP_FILES EXCLUDE REGEX ".*/widgets/windowrecorder\\.cpp$")
endif()

# The Vulkan renderer (src/gpu/vulkan*, docs/inprogress/2026-11-19-vulkan-renderer): the Vulkan loader and headers
# and glslang (macOS: Homebrew vulkan-loader, molten-vk, glslang; Linux: libvulkan-dev, glslang-dev, glslang-tools:
# Ubuntu 24.04's glslang CMake config stops the configure when the glslang binary is missing). Without them the
# screen renders with GL only. Ubuntu 24.04's headers (1.3.275) build it without VK_EXT_present_timing
# Linux only by default (the GL drivers there are the weak ones); macOS / Windows: -DUNREAL_VULKAN=ON
set(UNREAL_VULKAN_DEFAULT OFF)
if (UNIX AND NOT APPLE)
    set(UNREAL_VULKAN_DEFAULT ON)
endif ()
option(UNREAL_VULKAN "Build the Vulkan renderer when Vulkan and glslang are found" ${UNREAL_VULKAN_DEFAULT})
set(UNREAL_VULKAN_FOUND OFF)
if (UNREAL_VULKAN)
    find_package(Vulkan QUIET)
    find_package(glslang CONFIG QUIET)
    if (Vulkan_FOUND AND TARGET glslang::glslang AND TARGET glslang::SPIRV AND
        TARGET glslang::glslang-default-resource-limits)
        set(UNREAL_VULKAN_FOUND ON)
    endif ()
endif ()
message(STATUS "Vulkan renderer: ${UNREAL_VULKAN_FOUND}")
if (NOT UNREAL_VULKAN_FOUND)
    list(FILTER CPP_FILES EXCLUDE REGEX ".*/src/gpu/vulkan.*")
endif ()
set(UNREAL_VULKAN_LIBRARIES)
if (UNREAL_VULKAN_FOUND AND NOT TARGET unreal_vulkan)
    # Linked only (LINK_ONLY): their include directory is a package manager's whole one (Homebrew's
    # /opt/homebrew/include) that also holds another Qt's headers, which then shadow the Qt the app builds against
    # (QtCore/q20atomic.h including itself). The headers come from a directory of links to theirs alone
    add_library(unreal_vulkan INTERFACE)
    target_link_libraries(unreal_vulkan INTERFACE $<LINK_ONLY:Vulkan::Vulkan> $<LINK_ONLY:glslang::glslang>
                          $<LINK_ONLY:glslang::SPIRV> $<LINK_ONLY:glslang::glslang-default-resource-limits>)
    get_target_property(_glslangIncludes glslang::glslang INTERFACE_INCLUDE_DIRECTORIES)
    set(_vulkanShim "${CMAKE_CURRENT_BINARY_DIR}/vulkan-include")
    set(_vulkanIncludes)
    foreach (_dir IN LISTS Vulkan_INCLUDE_DIRS _glslangIncludes)
        if (EXISTS "${_dir}/QtCore" OR EXISTS "${_dir}/QtCore/qglobal.h")
            foreach (_sub vulkan vk_video glslang)
                if (EXISTS "${_dir}/${_sub}" AND NOT EXISTS "${_vulkanShim}/${_sub}")
                    file(MAKE_DIRECTORY "${_vulkanShim}")
                    file(CREATE_LINK "${_dir}/${_sub}" "${_vulkanShim}/${_sub}" SYMBOLIC)
                endif ()
            endforeach ()
            list(APPEND _vulkanIncludes "${_vulkanShim}")
        else ()
            list(APPEND _vulkanIncludes "${_dir}")
        endif ()
    endforeach ()
    list(REMOVE_DUPLICATES _vulkanIncludes)
    target_include_directories(unreal_vulkan SYSTEM INTERFACE ${_vulkanIncludes})
    # glslang's shared library: its users define this (its config's INTERFACE_COMPILE_DEFINITIONS)
    get_target_property(_glslangDefinitions glslang::glslang INTERFACE_COMPILE_DEFINITIONS)
    if (_glslangDefinitions)
        target_compile_definitions(unreal_vulkan INTERFACE ${_glslangDefinitions})
    endif ()
endif ()
if (UNREAL_VULKAN_FOUND)
    set(UNREAL_VULKAN_LIBRARIES unreal_vulkan)
    # Vulkan's idiom VkFoo info{VK_STRUCTURE_TYPE_FOO} zero-fills the rest of the struct on purpose; gcc's
    # -Wmissing-field-initializers names every member left out (clang and MSVC say nothing)
    if (CMAKE_CXX_COMPILER_ID MATCHES "GNU")
        set_source_files_properties(src/gpu/vulkandevice.cpp src/gpu/vulkanpresenter.cpp src/gpu/vulkansurface.cpp
            PROPERTIES COMPILE_OPTIONS -Wno-missing-field-initializers)
    endif ()
endif ()

set (SOURCES ${CPP_FILES})
message("CPP_FILES:${CPP_FILES}")

# UI files
file (GLOB_RECURSE UI_FILES ${SOURCE_DIR}/*.ui)
message("UI_FILES:${UI_FILES}")
QT6_WRAP_UI(UI_HEADERS ${UI_FILES})
message("UI_HEADERS:${UI_HEADERS}")

# Put binary and configuration files to /bin subfolder
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

# Create the executable
# macOS bundle icon: registered as a bundle resource so CMake places it in
# Contents/Resources at build time (matches MACOSX_BUNDLE_ICON_FILE below).
set(APP_ICON_MACOS "")
if (APPLE)
    set(APP_ICON_MACOS "${CMAKE_CURRENT_SOURCE_DIR}/install/macos/unreal.icns")
    set_source_files_properties(${APP_ICON_MACOS} PROPERTIES MACOSX_PACKAGE_LOCATION "Resources")
endif ()

# The CRT tables are built in floats and must be the same bits on every compiler (src/widgets/crtmath.h): no
# contraction of a multiply and an add into one fused instruction (clang and gcc do it by default on arm64)
set_source_files_properties(src/widgets/crtrenderer.cpp src/widgets/crtbeammodel.cpp src/widgets/crtbeamshapes.cpp
    PROPERTIES COMPILE_OPTIONS "$<IF:$<CXX_COMPILER_ID:MSVC>,/fp:precise,-ffp-contract=off>")

add_executable(${PROJECT_NAME} ${CPP_FILES} ${UI_HEADERS} ${APP_ICON_MACOS})
unreal_warnings(${PROJECT_NAME})
# The executable the PGO training runs (cmake/Pgo.cmake; MSVC instruments at this link)
unreal_pgo_target(${PROJECT_NAME})

# Application icon as a Qt resource (window / taskbar icon on Windows and Linux).
# AUTORCC is off, so the .qrc is compiled explicitly.
qt6_add_resources(APP_ICON_RESOURCES "${CMAKE_CURRENT_SOURCE_DIR}/resources/appicon.qrc")
target_sources(${PROJECT_NAME} PRIVATE ${APP_ICON_RESOURCES})

# Toolbar / status bar icons (monochrome SVGs, tinted at runtime to follow the platform theme)
qt6_add_resources(UI_ICON_RESOURCES "${CMAKE_CURRENT_SOURCE_DIR}/resources/icons.qrc")
target_sources(${PROJECT_NAME} PRIVATE ${UI_ICON_RESOURCES})

# The libretro CRT presets (tools/crt-shaders/import.py) as :/crt/<key>/: SlangPresetRunner, View > CRT Profile
file(GLOB_RECURSE CRT_PRESET_FILES CONFIGURE_DEPENDS RELATIVE "${ROOT_DIR}/data/shaders/crt" "${ROOT_DIR}/data/shaders/crt/*/*")
list(TRANSFORM CRT_PRESET_FILES PREPEND "${ROOT_DIR}/data/shaders/crt/")
qt6_add_resources(${PROJECT_NAME} "crtpresets" PREFIX "/crt" BASE "${ROOT_DIR}/data/shaders/crt" FILES ${CRT_PRESET_FILES})


# Set common target properties
target_include_directories(${PROJECT_NAME} PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/3rdparty"
    "${CMAKE_CURRENT_BINARY_DIR}"  # For Qt-generated ui_*.h headers
    "${CMAKE_BINARY_DIR}/generated"  # Configure-time generated headers (emulator/buildinfo.h)
    "${ROOT_DIR}/core/src"
    "${ROOT_DIR}/core"  # Added parent directory for proper automation includes
    "${ROOT_DIR}/core/automation"  # For automation headers
    "${ROOT_DIR}/core/automation/lua/3rdparty/lua/lua-5.4.6/include"  # For Lua headers
    "${ROOT_DIR}/core/automation/lua/3rdparty/sol2/include"  # For sol2 headers
)

# Add automation include directories if enabled
if (ENABLE_AUTOMATION)
    target_include_directories(${PROJECT_NAME} PRIVATE
        $<TARGET_PROPERTY:unrealng::automation,INTERFACE_INCLUDE_DIRECTORIES>
    )

    target_compile_definitions(${PROJECT_NAME} PRIVATE ENABLE_AUTOMATION)

    # Must exactly match the definitions in core/automation/CMakeLists.txt!!!
    target_compile_definitions(${PROJECT_NAME} PRIVATE
        $<$<BOOL:${ENABLE_LUA_AUTOMATION}>:ENABLE_LUA_AUTOMATION>
        $<$<BOOL:${ENABLE_PYTHON_AUTOMATION}>:ENABLE_PYTHON_AUTOMATION>
        $<$<BOOL:${ENABLE_WEBAPI_AUTOMATION}>:ENABLE_WEBAPI_AUTOMATION>
        $<$<BOOL:${ENABLE_CLI_AUTOMATION}>:ENABLE_CLI_AUTOMATION>
        $<$<BOOL:${ENABLE_GDB_AUTOMATION}>:ENABLE_GDB_AUTOMATION>
        $<$<BOOL:${ENABLE_DEZOG_AUTOMATION}>:ENABLE_DEZOG_AUTOMATION>
        $<$<BOOL:${ENABLE_ZESARUX_AUTOMATION}>:ENABLE_ZESARUX_AUTOMATION>
        $<$<BOOL:${ENABLE_MCP_AUTOMATION}>:ENABLE_MCP_AUTOMATION>
    )
endif ()

# Add recording include directories and definitions if enabled
if (ENABLE_RECORDING)
    target_include_directories(${PROJECT_NAME} PRIVATE
        "${ROOT_DIR}/core/recording/src"
    )
    target_compile_definitions(${PROJECT_NAME} PRIVATE ENABLE_RECORDING)
endif ()

if (UNREAL_TEST_HOOKS)
    target_compile_definitions(${PROJECT_NAME} PRIVATE UNREAL_TEST_HOOKS)
endif ()

# Debug configuration
if (CMAKE_BUILD_TYPE MATCHES Debug)
    message(STATUS "CMAKE_BUILD_TYPE:${CMAKE_BUILD_TYPE} - defining '_DEBUG'")
    target_compile_definitions(${PROJECT_NAME} PRIVATE _DEBUG)
endif ()

# Add include paths
target_include_directories(${PROJECT_NAME} PRIVATE
    ${CORE_LIBRARY_PATH}/src
    3rdparty/QHexView-5.0/include
)

# Link all dependencies
if (APPLE)
    target_link_directories(${PROJECT_NAME} PRIVATE /usr/lib)
    # CoreAudio: direct AudioObject property listener for device nominal
    # sample-rate changes (AppSoundManager nominal-rate watch)
    # Metal, QuartzCore, IOSurface, OpenGL: the native presenter (GL draws into IOSurfaces, CAMetalLayer shows them)
    set(common_libraries iconv "-framework CoreAudio" "-framework AppKit" "-framework Metal" "-framework QuartzCore"
        "-framework IOSurface" "-framework OpenGL" "-framework CoreVideo")
    find_package(Threads REQUIRED)
elseif (UNIX AND NOT APPLE)
    set(common_libraries -static-libstdc++)
    find_package(Threads REQUIRED)
endif ()

# Configure automation if enabled
if (INCLUDE_AUTOMATION)
    target_include_directories(${PROJECT_NAME} PRIVATE
        $<TARGET_PROPERTY:unrealng::automation,INTERFACE_INCLUDE_DIRECTORIES>
    )

    target_compile_definitions(${PROJECT_NAME} PRIVATE ENABLE_AUTOMATION)

    # Link with appropriate libraries based on automation type
    target_link_libraries(${PROJECT_NAME} PRIVATE
        ${common_libraries}
        Qt6::Core5Compat
        Qt6::Widgets
        Qt6::Multimedia
        Qt6::Svg
        Qt6::OpenGL
        Qt6::OpenGLWidgets
        $<$<PLATFORM_ID:Windows>:OpenGL::GL>
        QHexView

        unrealng::automation # This brings in core as PUBLIC dependency (core propagates unrealng::recording PUBLIC when ENABLE_RECORDING)
        ${CMAKE_DL_LIBS}
        Threads::Threads
    )

    # Link Winsock and crash handler deps on Windows
    if (WIN32)
        target_link_libraries(${PROJECT_NAME} PRIVATE ws2_32 dbghelp)
    endif ()
else ()
    # Link without automation
    target_link_libraries(${PROJECT_NAME} PRIVATE
        ${common_libraries}
        Qt6::Core5Compat
        Qt6::Widgets
        Qt6::Multimedia
        Qt6::Svg
        Qt6::OpenGL
        Qt6::OpenGLWidgets
        $<$<PLATFORM_ID:Windows>:OpenGL::GL>
        QHexView

        unrealng::core  # Keep this when automation is disabled (propagates unrealng::recording PUBLIC when ENABLE_RECORDING)
        ${CMAKE_DL_LIBS}
        Threads::Threads
    )
endif ()

# The GUI control plane (guicontrol/): the host unreal-qt serves its windows through
if (NOT TARGET guicontrol-widgets)
    add_subdirectory("${ROOT_DIR}/guicontrol" guicontrol)
endif ()
target_link_libraries(${PROJECT_NAME} PRIVATE guicontrol-widgets)

# data/streamdeck/gui-catalogue.json from the plane's declarations and unreal-qt's own (tools/guicatalogue.cpp); kept
# in the repository beside catalogue.json for the Stream Deck tools that run without a build. A cross build keeps it
if (NOT CMAKE_CROSSCOMPILING)
    add_executable(unreal-gui-catalogue tools/guicatalogue.cpp src/guiplane/unrealqtinterface.cpp)
    unreal_warnings(unreal-gui-catalogue)
    target_include_directories(unreal-gui-catalogue PRIVATE ${SOURCE_DIR})
    target_link_libraries(unreal-gui-catalogue PRIVATE guicontrol)
    set_target_properties(unreal-gui-catalogue PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
    # Windows finds the Qt DLLs on PATH only: the generator runs before any deployment copies them
    set(GUI_CATALOGUE_ENV "")
    if (WIN32)
        set(GUI_CATALOGUE_ENV ${CMAKE_COMMAND} -E env --modify "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>" --)
    endif ()
    add_custom_target(gui-catalogue ALL
        COMMAND ${GUI_CATALOGUE_ENV} $<TARGET_FILE:unreal-gui-catalogue> "${ROOT_DIR}/data/streamdeck/gui-catalogue.json"
        COMMENT "GUI catalogue: data/streamdeck/gui-catalogue.json"
        VERBATIM)
    add_dependencies(gui-catalogue unreal-gui-catalogue)
    add_dependencies(${PROJECT_NAME} gui-catalogue)
    # runtime-data copies data/streamdeck beside the executables: after the catalogue is written
    if (TARGET runtime-data)
        add_dependencies(runtime-data gui-catalogue)
    endif ()
endif ()

# The DXGI presenter (platform/windows/dxgipresenter.cpp): D3D11 swap chain, its shaders, the kernel vblank wait
if (WIN32)
    target_link_libraries(${PROJECT_NAME} PRIVATE d3d11 dxgi d3dcompiler gdi32)
    # The session's moves between a remote desktop and the console (mainwindow_display.cpp)
    target_link_libraries(${PROJECT_NAME} PRIVATE wtsapi32)
endif ()

# The Vulkan renderer
if (UNREAL_VULKAN_FOUND)
    target_link_libraries(${PROJECT_NAME} PRIVATE ${UNREAL_VULKAN_LIBRARIES})
    target_compile_definitions(${PROJECT_NAME} PRIVATE UNREAL_VULKAN)
    if (UNIX AND NOT APPLE)
        # The window's wl_surface / X11 display (gpu/vulkansurface.cpp): QPlatformNativeInterface
        find_package(Qt6 COMPONENTS GuiPrivate QUIET)
        if (TARGET Qt6::GuiPrivate)
            target_link_libraries(${PROJECT_NAME} PRIVATE Qt6::GuiPrivate)
        endif ()
    endif ()
    if (APPLE)
        target_link_libraries(${PROJECT_NAME} PRIVATE "-framework QuartzCore")
    endif ()
endif ()

# The media signatures (core/swsignature): the controller manager's signature hook (hostcontrollers.cpp). With automation
# they come through unrealng::automation (PUBLIC), placed after the automation libraries that need them; linked here as
# well, they stood on the link line twice ("ld: warning: ignoring duplicate libraries")
if (TARGET unrealng::swsignature AND NOT INCLUDE_AUTOMATION)
    target_link_libraries(${PROJECT_NAME} PRIVATE unrealng::swsignature)
endif ()

# Define data paths
set(DATA_PATH "${ROOT_DIR}/data")
set(CONFIGS_DIR "${DATA_PATH}/configs")

# Runtime resources are copied once by the shared runtime-data target (root CMakeLists.txt)
add_dependencies(${PROJECT_NAME} runtime-data)

# These install rules are already covered by the common install rules above

# Debug output
message(STATUS "Binary: ${CMAKE_BINARY_DIR}/${PROJECT_NAME}")

# ======================================================
# Installer Configuration
# ======================================================

# Include CPack for packaging
# No CPack needed for direct packaging
include(InstallRequiredSystemLibraries)

# Set package output directory
set(CPACK_PACKAGE_DIRECTORY "${CMAKE_BINARY_DIR}/packages")

# Package version information
set(PACKAGE_VERSION "1.0.0")
set(PACKAGE_VERSION_MAJOR "1")
set(PACKAGE_VERSION_MINOR "0")
set(PACKAGE_VERSION_PATCH "0")

# ======================================================
# Platform-specific installer configurations
# ======================================================

# macOS specific packaging
if(APPLE)
    # Find macdeployqt from Qt installation
    find_program(MACDEPLOYQT_EXECUTABLE macdeployqt
        HINTS "${QT_FOUND_PATH}/bin" "$ENV{HOME}/Qt/6.9.3/macos/bin"
    )
    
    # Create a custom target for macOS packaging
    set(UNREAL_QT_STAGING_DIR "${CMAKE_BINARY_DIR}/packages/UnrealNG-Staging")
    add_custom_target(package_macos
        # 1. Staging Setup
        COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_BINARY_DIR}/packages"
        COMMAND ${CMAKE_COMMAND} -E remove_directory "${UNREAL_QT_STAGING_DIR}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${UNREAL_QT_STAGING_DIR}"
        
        # 2. Copy App Bundle (preserving symlinks)
        COMMAND cp -a "${CMAKE_BINARY_DIR}/bin/unreal-qt.app" "${UNREAL_QT_STAGING_DIR}/UnrealNG.app"
        
        # 3. Inject Resources before signing
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/data/fonts" "${UNREAL_QT_STAGING_DIR}/UnrealNG.app/Contents/Resources/fonts"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/data/rom" "${UNREAL_QT_STAGING_DIR}/UnrealNG.app/Contents/Resources/rom"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/data/symbols" "${UNREAL_QT_STAGING_DIR}/UnrealNG.app/Contents/Resources/symbols"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/data/midi" "${UNREAL_QT_STAGING_DIR}/UnrealNG.app/Contents/Resources/midi"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/data/testrom" "${UNREAL_QT_STAGING_DIR}/UnrealNG.app/Contents/Resources/rom"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/data/boot" "${UNREAL_QT_STAGING_DIR}/UnrealNG.app/Contents/Resources/boot"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/data/configs" "${UNREAL_QT_STAGING_DIR}/UnrealNG.app/Contents/Resources/configs"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/data/controllers" "${UNREAL_QT_STAGING_DIR}/UnrealNG.app/Contents/Resources/controllers"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/data/software" "${UNREAL_QT_STAGING_DIR}/UnrealNG.app/Contents/Resources/software"
        COMMAND ${CMAKE_COMMAND} "-DDEST=${UNREAL_QT_STAGING_DIR}/UnrealNG.app/Contents/Resources/configs" -P "${ROOT_DIR}/cmake/ExtractConfigImages.cmake"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/core/automation/webapi/resources/html" "${UNREAL_QT_STAGING_DIR}/UnrealNG.app/Contents/Resources/html"

        # 4. Deploy Qt frameworks
        COMMAND "${MACDEPLOYQT_EXECUTABLE}" "${UNREAL_QT_STAGING_DIR}/UnrealNG.app" -always-overwrite
        
        # 5. Sign with hardened runtime and entitlements
        COMMAND codesign --force --deep --options runtime --entitlements "${ROOT_DIR}/install/macos/entitlements.plist" --sign - "${UNREAL_QT_STAGING_DIR}/UnrealNG.app"
        
        # 6. Create DMG from staging
        COMMAND ${CMAKE_COMMAND} "-DVOLNAME=UnrealNG" "-DSRCFOLDER=${UNREAL_QT_STAGING_DIR}" "-DDMG=${CMAKE_BINARY_DIR}/packages/UnrealNG.dmg" -P "${CMAKE_CURRENT_LIST_DIR}/../cmake/HdiutilCreate.cmake"
        
        DEPENDS ${PROJECT_NAME}
        COMMENT "Creating individual macOS DMG package for UnrealNG (signed with entitlements)"
    )
    
    # Create a macOS application bundle
    set_target_properties(${PROJECT_NAME} PROPERTIES
        MACOSX_BUNDLE TRUE
        MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/install/macos/Info.plist"
        MACOSX_BUNDLE_BUNDLE_NAME "UnrealNG"
        MACOSX_BUNDLE_BUNDLE_VERSION "${PACKAGE_VERSION}"
        MACOSX_BUNDLE_SHORT_VERSION_STRING "${PACKAGE_VERSION}"
        MACOSX_BUNDLE_ICON_FILE "unreal.icns"
        MACOSX_BUNDLE_GUI_IDENTIFIER "com.unrealng.emulator"
        MACOSX_BUNDLE_COPYRIGHT "Copyright © 2025 UnrealNG Team"
    )
    
    # Copy required resources to the bundle (the icon is a bundle source, see add_executable)
    add_custom_command(TARGET ${PROJECT_NAME} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:${PROJECT_NAME}>/../Resources"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${ROOT_DIR}/data/fonts" "$<TARGET_FILE_DIR:${PROJECT_NAME}>/../Resources/fonts"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${ROOT_DIR}/data/rom" "$<TARGET_FILE_DIR:${PROJECT_NAME}>/../Resources/rom"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${ROOT_DIR}/data/symbols" "$<TARGET_FILE_DIR:${PROJECT_NAME}>/../Resources/symbols"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${ROOT_DIR}/data/midi" "$<TARGET_FILE_DIR:${PROJECT_NAME}>/../Resources/midi"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${ROOT_DIR}/data/testrom" "$<TARGET_FILE_DIR:${PROJECT_NAME}>/../Resources/rom"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${ROOT_DIR}/data/boot" "$<TARGET_FILE_DIR:${PROJECT_NAME}>/../Resources/boot"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${ROOT_DIR}/data/configs" "$<TARGET_FILE_DIR:${PROJECT_NAME}>/../Resources/configs"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${ROOT_DIR}/data/controllers" "$<TARGET_FILE_DIR:${PROJECT_NAME}>/../Resources/controllers"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${ROOT_DIR}/data/software" "$<TARGET_FILE_DIR:${PROJECT_NAME}>/../Resources/software"
        COMMAND ${CMAKE_COMMAND} "-DDEST=$<TARGET_FILE_DIR:${PROJECT_NAME}>/../Resources/configs" -P "${ROOT_DIR}/cmake/ExtractConfigImages.cmake"
        # WebAPI HTML resources (404 page, index, etc.)
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${ROOT_DIR}/core/automation/webapi/resources/html" "$<TARGET_FILE_DIR:${PROJECT_NAME}>/../Resources/html"
        # Bump the bundle mtime so Finder/Dock drop their cached icon for this path
        COMMAND touch "$<TARGET_BUNDLE_DIR:${PROJECT_NAME}>"
    )
endif()

# Windows specific packaging
if(WIN32)
    # Include the shared Windows Qt deployment module
    include(${ROOT_DIR}/cmake/WinDeployQt.cmake)
    setup_windows_qt_deployment(${PROJECT_NAME})
    
    # Create a custom target for Windows packaging that builds without tests
    add_custom_target(package_windows
        COMMAND ${CMAKE_COMMAND} -E echo "Building Windows package..."
        # First configure and build without tests
        COMMAND ${CMAKE_COMMAND} -DBUILD_TESTS=OFF ${CMAKE_SOURCE_DIR}
        COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --target ${PROJECT_NAME}
        # Create package directory
        COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_BINARY_DIR}/packages/UnrealNG"
        # Only copy the main executable
        COMMAND ${CMAKE_COMMAND} -E copy "${CMAKE_BINARY_DIR}/bin/${PROJECT_NAME}.exe" "${CMAKE_BINARY_DIR}/packages/UnrealNG/"
        # Copy only necessary resources
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_BINARY_DIR}/bin/fonts" "${CMAKE_BINARY_DIR}/packages/UnrealNG/fonts"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_BINARY_DIR}/bin/rom" "${CMAKE_BINARY_DIR}/packages/UnrealNG/rom"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_BINARY_DIR}/bin/symbols" "${CMAKE_BINARY_DIR}/packages/UnrealNG/symbols"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_BINARY_DIR}/bin/midi" "${CMAKE_BINARY_DIR}/packages/UnrealNG/midi"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_BINARY_DIR}/bin/boot" "${CMAKE_BINARY_DIR}/packages/UnrealNG/boot"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_BINARY_DIR}/bin/configs" "${CMAKE_BINARY_DIR}/packages/UnrealNG/configs"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_BINARY_DIR}/bin/controllers" "${CMAKE_BINARY_DIR}/packages/UnrealNG/controllers"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_BINARY_DIR}/bin/software" "${CMAKE_BINARY_DIR}/packages/UnrealNG/software"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_BINARY_DIR}/bin/resources/html" "${CMAKE_BINARY_DIR}/packages/UnrealNG/resources/html"
        # Create the final zip package
        COMMAND ${CMAKE_COMMAND} -E tar "cf" "${CMAKE_BINARY_DIR}/packages/UnrealNG-Windows.zip" "--format=zip" "--" "${CMAKE_BINARY_DIR}/packages/UnrealNG"
        COMMENT "Creating Windows package in ${CMAKE_BINARY_DIR}/packages"
    )
    
    # Add Windows RC file for icon and version information
    configure_file("${CMAKE_CURRENT_SOURCE_DIR}/install/windows/app.rc.in"
                   "${CMAKE_CURRENT_BINARY_DIR}/app.rc" @ONLY)
    target_sources(${PROJECT_NAME} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/app.rc")
endif()

# Linux specific packaging
if(UNIX AND NOT APPLE)
    # Create a custom target for Linux packaging
    add_custom_target(package_linux
        COMMAND ${CMAKE_COMMAND} -E echo "Building Linux package..."
        COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_BINARY_DIR}/packages"
        COMMAND ${CMAKE_COMMAND} -E copy "${CMAKE_BINARY_DIR}/bin/unreal-qt" "${CMAKE_BINARY_DIR}/packages/unreal-qt"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_BINARY_DIR}/bin/fonts" "${CMAKE_BINARY_DIR}/packages/fonts"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_BINARY_DIR}/bin/rom" "${CMAKE_BINARY_DIR}/packages/rom"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_BINARY_DIR}/bin/symbols" "${CMAKE_BINARY_DIR}/packages/symbols"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_BINARY_DIR}/bin/midi" "${CMAKE_BINARY_DIR}/packages/midi"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_BINARY_DIR}/bin/boot" "${CMAKE_BINARY_DIR}/packages/boot"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_BINARY_DIR}/bin/configs" "${CMAKE_BINARY_DIR}/packages/configs"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_BINARY_DIR}/bin/controllers" "${CMAKE_BINARY_DIR}/packages/controllers"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_BINARY_DIR}/bin/software" "${CMAKE_BINARY_DIR}/packages/software"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_BINARY_DIR}/bin/resources/html" "${CMAKE_BINARY_DIR}/packages/resources/html"
        # Desktop integration files in XDG layout (copy share/ into ~/.local/share or /usr/share)
        COMMAND ${CMAKE_COMMAND} -E copy "${CMAKE_CURRENT_SOURCE_DIR}/install/linux/unrealng.desktop" "${CMAKE_BINARY_DIR}/packages/share/applications/unrealng.desktop"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/install/linux/icons" "${CMAKE_BINARY_DIR}/packages/share/icons"
        COMMAND ${CMAKE_COMMAND} -E tar "cfz" "${CMAKE_BINARY_DIR}/packages/UnrealNG-Linux.tar.gz" "--" "${CMAKE_BINARY_DIR}/packages/unreal-qt" "${CMAKE_BINARY_DIR}/packages/fonts" "${CMAKE_BINARY_DIR}/packages/rom" "${CMAKE_BINARY_DIR}/packages/boot" "${CMAKE_BINARY_DIR}/packages/configs" "${CMAKE_BINARY_DIR}/packages/resources" "${CMAKE_BINARY_DIR}/packages/share"
        DEPENDS ${PROJECT_NAME}
        COMMENT "Creating Linux package in ${CMAKE_BINARY_DIR}/packages"
    )
endif()

# Add a general packaging target that builds the appropriate package for the current platform
add_custom_target(package_all
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_BINARY_DIR}/packages"
    COMMAND ${CMAKE_CPACK_COMMAND} -C $<CONFIG> --config "${CMAKE_BINARY_DIR}/CPackConfig.cmake" -B "${CMAKE_BINARY_DIR}/packages"
    DEPENDS ${PROJECT_NAME}
    COMMENT "Creating package for current platform in ${CMAKE_BINARY_DIR}/packages"
)

# ========================================
# hud-core-tests: Dedicated Qt-free test suite (verifies detachment)
# ========================================
if (TESTS)
    file(GLOB_RECURSE HUD_TEST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/hud/*.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/hud/core/*.cpp"
        # The media panel's Qt-free model (src/media/core) is tested here too
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/media/*.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/media/core/*.cpp"
        # ... and the Network window's (src/network/core)
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/network/*.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/network/core/*.cpp"
    )
    add_executable(hud-core-tests ${HUD_TEST_SOURCES})
    unreal_warnings(hud-core-tests)
    set_target_properties(hud-core-tests PROPERTIES
        AUTOMOC OFF
        AUTOUIC OFF
        AUTORCC OFF
        CXX_STANDARD 20
        CXX_STANDARD_REQUIRED ON
    )
    target_include_directories(hud-core-tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/hud/core"
        "${ROOT_DIR}/core/src"
        "${ROOT_DIR}/core/src/common"
        "${ROOT_DIR}/core/src/emulator"
        "${ROOT_DIR}/core/tests"
    )
    target_link_libraries(hud-core-tests PRIVATE
        unrealng::core
        gtest_main
        # MinGW has no gtest targets (core/tests compiles the sources in): -lgtest_main needs -lgtest after it
        gtest
    )

    # unreal-qt-tests: front-end classes that need Qt (offscreen platform, real Qt events).
    # First: the host mouse capture's release key and gate (mouse-manager design §3.3)
    set(UNREAL_QT_TEST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/qttestmain.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/mousecapturecontroller_test.cpp"
        # The GUI control plane (guicontrol/): host, client, discovery, the window binding
        "${ROOT_DIR}/guicontrol/tests/guicontrol_test.cpp"
        # The shipped controller profiles bind GUI commands of the plane, never GUI actions of the core
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/guiplaneprofiles_test.cpp"
        # A binding naming a plane command runs on the host in process (design §4.7)
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/guiactions_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/controllers/guiactions.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/controllers/guiactions.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/guiplane/unrealqtinterface.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/guiplane/unrealqtinterface.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/emulator/mousecapturecontroller.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/emulator/mousecapturecontroller.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/windows/mousecapture_windows.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/windows/mousecapture_windows.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/windows/cursortravel.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/cursortravel_test.cpp"
        # The Machine menu's host keyboard state against an instance automation removes
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/hostkeyboardmenu_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/emulator/hostkeyboardmenu.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/emulator/hostkeyboardmenu.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/emulator/emulatorbinding.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/emulator/emulatorbinding.h"
        # The FT812 Debug window's rows (line-budget-metrics.md §3.3)
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/ft812linebudgetview_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/vdac2/ft812linebudgetview.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/vdac2/ft812linebudgetview.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/vdac2/ft812linechart.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/vdac2/ft812linechart.h"
        # The status bar's video mode label (Sprinter: Spectrum mode vs native modes)
        # The TTD timeline's write journal band (D40)
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/journalspanslider_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/widgets/journalspanslider.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/widgets/journalspanslider.h"
        # The TTD panel: the Advanced row's recording options, Build Journal only where it is missing
        # Automation sessions in the GUI: the lock, take back, allow again (execution arbiter X7c)
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/remotecontrolguard_test.cpp"
        # The remote control bar's line sits on the bar's axis, level with the buttons' text
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/remotecontrolrow_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/widgets/remotecontrolrow.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/widgets/remotecontrolrow.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/widgets/inkcentre.h"
        # Tab bars that scroll, an arrow at each end (the Embedded debugger's side tabs)
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/tabscrollarrows_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/widgets/tabscrollarrows.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/widgets/tabscrollarrows.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/emulator/remotecontrolguard.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/emulator/remotecontrolguard.h"
        # The HUD drawn once per change: a session's indicator is not laid out again on every frame
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/hudoverlay_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/hud/qt/hudoverlay.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/hud/qt/hudoverlay.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/hud/core/hudmodel.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/hud/core/hudtheme.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/hud/core/hudanimator.cpp"
        # Companion clients in the GUI: the pairing prompt, the Companions dialog (companion client design)
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/companioncontroller_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/emulator/companioncontroller.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/emulator/companioncontroller.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/ttdwidget_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/recordingsettings_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/recordingplan_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/widgets/ttdwidget.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/widgets/ttdwidget.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/widgets/ttdbranchcommands.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/widgets/ttdbranchcommands.h"
        # The TTD panel's Branches row: the lanes, the actions, the slider's fork marks (TTD branches surfaces.md §1)
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/ttdwidget_branches_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/widgets/branchlanes.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/widgets/branchlanes.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/widgets/tintedsvgicon.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/widgets/tintedsvgicon.h"
        # The window as a view of TargetState, the surface icon and the surfaces table (Stream Deck targeting.md)
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/surfacetargets_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/controllers/surfacetargets.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/controllers/surfacetargets.h"
        # The handheld menu's browser: a slot that takes a host folder is offered the folder shown
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/handheldbrowser_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/handheld/handheldbrowser.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/handheld/handheldbrowser.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/controllers/surfacestable.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/controllers/surfacestable.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/controllers/surfacestatusicon.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/controllers/surfacestatusicon.h"
        # The controllers dialog's pieces: connector LED, patch cords, test panel, toasts, hotspot editor (ui-ux.md)
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/controllersui_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/controllers/connectorview.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/controllers/connectorview.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/controllers/connectorcard.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/controllers/connectorcard.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/controllers/patchcordoverlay.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/controllers/patchcordoverlay.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/controllers/devicetestpanel.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/controllers/devicetestpanel.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/controllers/controllertoast.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/controllers/controllertoast.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/controllers/hotspoteditor.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/controllers/hotspoteditor.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/controllers/controllerpicture.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/controllers/controllerpicture.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/controllers/learnwizard.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/controllers/learnwizard.h"
        # Tools > Stream Deck...: the daemon's supervision, settings, the pairing approved here (Stream Deck daemon.md §7)
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/streamdeckdialog_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/controllers/streamdeckpage.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/controllers/streamdeckpage.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/controllers/studiolauncher.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/controllers/studiolauncher.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/widgets/statusindicator.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/widgets/statusindicator.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/statusbarvideomode_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/widgets/statusbarvideomode.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/widgets/statusbarvideomode.h"
        # Focus out releases the held keys (physical and matrix)
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/keyboardmanager_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/emulator/keyboardmanager.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/emulator/keyboardmanager.h"
        # The UI's TTD observers poll a session other threads record, stop and invalidate
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/ttdsessionobserver_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/emulator/ttdsessionobserver.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/emulator/ttdsessionobserver.h"
        # The Slots window: plan preview, plug with the confirmation, removed cards named with Undo (ZX-bus slots)
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/slotswindow_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/nextlayerswindow_test.cpp"
        # The on-screen keyboard: the machines' own keyboards (POC 031 pictures), what a click posts
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/osdkeyboardwindow_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/osdkeyboard/osdkeyboardwindow.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/osdkeyboard/osdkeyboardwindow.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/osdkeyboard/keyboardpicture.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/osdkeyboard/keyboardpicture.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/nextlayers/nextlayerswindow.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/nextlayers/nextlayerswindow.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/cardslots/slotchangecontroller.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/cardslots/slotchangecontroller.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/cardslots/slotswindow.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/cardslots/slotswindow.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/cardslots/slotconfigdialog.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/cardslots/slotconfigdialog.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/cardslots/midiactivitywindow.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/cardslots/midiactivitywindow.h"
        # The debugger's Device memory dialog (debugger additions TODO A2q)
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/devicememorydialog_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/devicememorydialog.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/devicememorydialog.h"
        # The debugger's memory view at a stop: only the rows changed are painted again (gs-debugger design §7.3)
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/qhexviewrepaint_test.cpp"
        # The debugger's Disk sector dialog (debugger additions tdd §3)
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/disksectordialog_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/disksectordialog.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/disksectordialog.h"
        # The debugger's Disk files dialog (unreal-asm A7)
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/diskfilesdialog_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/diskfilesdialog.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/diskfilesdialog.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/livesourcewindow_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/livesourcewindow.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/livesourcewindow.h"
        # The label editor's Sets tab (symbols S5)
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/symbolsetspanel_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/symbolsetspanel.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/symbolsetspanel.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/symbolbundlepreferences_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/symbolbundlepreferences.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/symbolbundlepreferences.h"
        # The breakpoint editor's condition: checked while typed, the reason and its place shown
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/breakpointeditor_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/breakpointeditor.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/breakpointeditor.h"
        # The per-hit record of a counting breakpoint: the editor's fields, the list's expanding rows (PLAN #122 V4)
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/breakpointhits_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/breakpointdialog.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/breakpointdialog.h"
        # The debugger's stop line: the breakpoint the machine stopped at, in words
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/breakpointstopline_test.cpp"
        # The card's breakpoints: event kinds, the card CPU's manager, the list's CPU column (gs-debugger TODO P5.3)
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/breakpointcardevents_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/breakpointstopline.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/breakpointstopline.h"
        # The Embedded debugger's time controls and branch drop-down (TTD branches debuggers.md §4)
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/debuggertimetravel_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/debuggertimetravel.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/debuggertimetravel.h"
        # The Embedded debugger's processor tabs: Main CPU and each sound card CPU fitted (gs-debugger design §7.3)
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/debuggercputabs_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/debuggercpu.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/debuggercpu.h"
        # The card run controls: Run to's card entries, Step other, Ctrl+1 / Ctrl+2 (gs-debugger TODO P5.4)
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/debuggercardrun_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/debuggercardrun.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/debuggercardrun.h"
        # The debugger's machine panels: CMOS clock, port watch, port events (enhancements #4, #6, #7)
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/debuggerpanels_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/rtcdialog.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/rtcdialog.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/portwatchdialog.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/portwatchdialog.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/porteventsdialog.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/porteventsdialog.h"
        # The debugger's set-when-changed helpers: a scroll bar that repaints only when its handle moves (§7.3)
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/widgetupdates_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/widgetupdates.h"
        # The disassembly view's row strip: up N then down N shows the same rows (disasm virtual scroll §3.4)
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/disassemblystrip_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/disassemblystrip.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/disassemblystrip.h"
        # The disassembly's source column: the debug info's line by the mapped page, stale rows (phase1-debuginfo-plan §3.4)
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/disassemblysource_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/disassemblysource.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/disassemblysource.h"
        # The debugger's PC history dialog (debugger additions tdd §7)
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/pchistorypane_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/pchistorypane.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/pchistorypane.h"
        # The debugger's ZX Spectrum Next panes: NextREG, MMU, Copper, Sprites, DMA, CTC / IM2 (Next TODO "Qt panels")
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/nextpanes_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/nextpanes.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/nextpanes.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/reportpane.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/reportpane.h"
        # The debugger's General Sound panes: log, protocol, firmware, hardware, stats (gs-debugger TODO P5.1)
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/cardpanes_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/cardpanes.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/cardpanes.h"
        # The NeoGS boards (gs-debugger TODO P5.5): the core's device boards drawn by one renderer
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/boardpane.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/boardpane.h"
        # The Devices tab: a tab per device board (hand-written and catalog), the board renderer per tab
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/devicetabs_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/devicetabs.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/devicetabs.h"
        # The NeoGS DMA pane's ZX-DMA trace (Trace ▸, gui-card-debugger.md B3.2)
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/zxdmatraceview.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/zxdmatraceview.h"
        # The lightweight player's inspector panes: interpreter, player (gs-debugger TODO P5.5, A10)
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/gslwpane.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/gslwpane.h"
        # The protocol monitor tab: strip, error tile, the log following its tail (gs-debugger TODO P5.6, A5.3)
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/gsmonitorpane.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/gsmonitorpane.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/gssendpane.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/gssendpane.h"
        # The twin timeline strip: both CPUs on one clock (gs-debugger TODO P5.6 phase 2, A5.1)
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/twintimelineview_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/twintimelineview.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/twintimelineview.h"
        # The analysis tabs: objects, dispatch, unknown commands, writers (gs-debugger TODO P5.6, A5.2a)
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/gsanalysispane.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/gsanalysispane.h"
        # The card CPU analysis tabs: profiler, events, coverage, heat map (gs-debugger TODO P5.6, A5.2a)
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/gscpuanalysispane.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/gscpuanalysispane.h"
        # The Section timer tab: marker profiling (the feature sectiontimer), its pairs, statistics and passes
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/sectiontimerpane_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/sectiontimerpane.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/debugger/sectiontimerpane.h"
        # The NeoGS SD card pane's "Open media panel" (gs-debugger N8): the media panel focused on the card's slot
        "${CMAKE_CURRENT_SOURCE_DIR}/src/media/mediapanelwindow.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/media/mediapanelwindow.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/media/flattendialog.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/media/flattendialog.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/media/core/mediapanelmodel.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/media/core/mediapanelmodel.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/media/core/flattenchoice.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/media/core/flattenchoice.h"
        # The Network traffic window (network #91 T4): rows, filter, decode, Seek here
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/trafficwindow_test.cpp"
        # Windows against an instance automation removes while they show it (BUGS.md #11)
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/removalrace_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/network/trafficwindow.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/network/trafficwindow.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/network/core/trafficpanelmodel.cpp"
        # File > Save Snapshot: the formats the machine can be saved in now (snapshot pipeline P6)
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/savesnapshotchoices_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/emulator/savesnapshotchoices.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/emulator/savesnapshotchoices.h"
        # Machine > Transfer State To: open instances, models, the request and the report (model what-if W0b)
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/statetransferchoices_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/emulator/statetransferchoices.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/emulator/statetransferchoices.h"
        # The CRT model both screen backends share: the GPU picture is the software one bit for bit
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/crtrenderer_test.cpp"
        # The picture on a scaled desktop: a whole View > Scale in whole device pixels, no column lost (Windows 125 % / 150 %)
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/picturefit_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/widgets/picturefit.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/widgets/crtrenderer.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/widgets/crtrenderer.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/widgets/crtprofiles.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/widgets/crtprofiles.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/widgets/crtrows.h"
        # The integer models of the libretro shaders: the GPU picture is the software one bit for bit
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/crtbeammodel_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/widgets/crtbeammodel.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/widgets/crtbeammodel.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/widgets/crtbeamshapes.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/widgets/crtbeammodelgpu.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/widgets/crtbeammodelgpu.h"
        # Smooth motion's GPU passes: the CPU reference's pictures bit for bit (skips without a 3.3 core context)
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/smoothmotiongpu_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/widgets/smoothmotiongpu.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/widgets/smoothmotiongpu.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/gpupasstimes_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/widgets/gpupasstimes.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/widgets/gpupasstimes.h"
        # The libretro presets of data/shaders/crt on the slang runner (GPU: skips without a 3.3 core context)
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/slangpresetrunner_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/widgets/slangpresetrunner.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/widgets/slangpresetrunner.h"
        # Tools > Video Synchronization: fixed cells, nothing moves while the values change
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/videosyncwindow_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/ui/videosyncwindow.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/ui/videosyncwindow.h"
        # The native presenters' adaptive lead, the screen window's presenter recovery, their shared statistics
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/presentlead_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/presentslot_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/presentlead.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/presentslot.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/presenterrecovery_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/presenterrecovery.h"
        # The timed GL swap's present thread, stopped with a bounded wait: a thread stuck in the swap's wait is let go
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/boundedthread_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/boundedthread.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/presentstats_test.cpp"
        # The presenters' VRR verdict: from the screen's refreshes against the presents alone
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/vrrprobe_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/vrrprobe.h"
        # The Linux presenter's decisions (VRR, swap mode, timed swap, vblank grid, RandR mode), on every platform
        # The files a drag carries: Finder's file references Qt leaves empty, a stale volume id, a refusal that says why
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/droppaths_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/media/droppaths.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/media/droppaths.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/media/floppymove.h"
        # The drop zones: held still, a drop goes where a quick drop would (drive A), not to the tile under the cursor
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/droptargetoverlay_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/media/droptargetoverlay.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/media/droptargetoverlay.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/media/core/droptargetlayout.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/media/core/droptargetlayout.h"
        # The GPU layer: every pass on GL and Vulkan, the pictures compared (skips without a context / a Vulkan GPU)
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/gpucompare_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/gpu/gpudevice.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/gpu/gpudevice.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/gpu/gldevice.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/gpu/gldevice.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/linuxpresent_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/linuxpresent.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/nativepresenter.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/nativepresenter.h"
    )
    if (APPLE)
        list(APPEND UNREAL_QT_TEST_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/macos/mousecapture_macos.mm")
        list(APPEND UNREAL_QT_TEST_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/macos/droppaths_macos.mm")
    endif()
    if (WIN32)
        # The DXGI presenter made anew for the same window (a real window and interop: skips without them)
        list(APPEND UNREAL_QT_TEST_SOURCES
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/qt/dxgipresenter_test.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/windows/dxgipresenter.cpp")
    endif()
    if (UNREAL_VULKAN_FOUND)
        list(APPEND UNREAL_QT_TEST_SOURCES
            "${CMAKE_CURRENT_SOURCE_DIR}/src/gpu/vulkandevice.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/src/gpu/vulkandevice.h")
    endif()
    add_executable(unreal-qt-tests ${UNREAL_QT_TEST_SOURCES})
    unreal_warnings(unreal-qt-tests)
    # The tests boot machines from bin/configs and bin/rom: built alone (a sanitizer run) nothing else copies them
    add_dependencies(unreal-qt-tests runtime-data)
    set_target_properties(unreal-qt-tests PROPERTIES
        AUTOMOC ON
        AUTOUIC OFF
        AUTORCC OFF
        CXX_STANDARD 20
        CXX_STANDARD_REQUIRED ON
    )
    target_include_directories(unreal-qt-tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/hud/core"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/hud/qt"
        "${CMAKE_CURRENT_SOURCE_DIR}/3rdparty/QHexView-5.0/include"
        "${ROOT_DIR}/core/src"
        "${ROOT_DIR}/core/src/common"
        "${ROOT_DIR}/core/src/emulator"
        "${ROOT_DIR}/core/tests"
    )
    target_link_libraries(unreal-qt-tests PRIVATE
        unrealng::core
        guicontrol-widgets
        Qt6::Widgets
        Qt6::OpenGL
        $<$<PLATFORM_ID:Windows>:OpenGL::GL>
        Qt6::Svg
        QHexView
        gtest
    )
    if (APPLE)
        target_link_libraries(unreal-qt-tests PRIVATE "-framework AppKit" "-framework ApplicationServices")
    endif()
    if (UNREAL_VULKAN_FOUND)
        target_link_libraries(unreal-qt-tests PRIVATE ${UNREAL_VULKAN_LIBRARIES})
        target_compile_definitions(unreal-qt-tests PRIVATE UNREAL_VULKAN)
    endif()
    if (UNREAL_TEST_HOOKS)
        target_compile_definitions(unreal-qt-tests PRIVATE UNREAL_TEST_HOOKS)
    endif()
    if (WIN32)
        target_link_libraries(unreal-qt-tests PRIVATE d3d11 dxgi d3dcompiler gdi32)
    endif()

    # The CRT picture of still frames for the gallery and the comparison with librashader (tools/crt-shaders)
    add_executable(crt-render
        "${ROOT_DIR}/tools/crt-shaders/crt-render.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/widgets/crtrenderer.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/widgets/crtprofiles.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/widgets/crtbeammodel.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/widgets/crtbeamshapes.cpp"
        "${ROOT_DIR}/core/src/common/threadpool.cpp"  # ForRows' workers (crtrows.h)
        "${ROOT_DIR}/core/src/common/threadhelper.cpp"
    )
    unreal_warnings(crt-render)
    set_target_properties(crt-render PROPERTIES AUTOMOC OFF AUTOUIC OFF AUTORCC OFF CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
    target_include_directories(crt-render PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src" "${ROOT_DIR}/core/src")
    target_link_libraries(crt-render PRIVATE Qt6::Gui)
endif()

# <Diagnostics>
message(STATUS "<unreal-qt diagnostics>")
message(STATUS "Options:")
message(STATUS "  ENABLE_AUTOMATION: ${ENABLE_AUTOMATION}")
message(STATUS "    ENABLE_LUA_AUTOMATION: ${ENABLE_LUA_AUTOMATION}")
message(STATUS "    ENABLE_PYTHON_AUTOMATION: ${ENABLE_PYTHON_AUTOMATION}")
message(STATUS "    ENABLE_WEBAPI_AUTOMATION: ${ENABLE_WEBAPI_AUTOMATION}")
message(STATUS "    ENABLE_CLI_AUTOMATION: ${ENABLE_CLI_AUTOMATION}")
message(STATUS "    ENABLE_GDB_AUTOMATION: ${ENABLE_GDB_AUTOMATION}")
message(STATUS "    ENABLE_DEZOG_AUTOMATION: ${ENABLE_DEZOG_AUTOMATION}")
message(STATUS "    ENABLE_ZESARUX_AUTOMATION: ${ENABLE_ZESARUX_AUTOMATION}")
message(STATUS "    ENABLE_MCP_AUTOMATION: ${ENABLE_MCP_AUTOMATION}")
message(STATUS "  ENABLE_RECORDING: ${ENABLE_RECORDING}")
message(STATUS "Settings:")
message(STATUS "  PROJECT_NAME:        ${PROJECT_NAME}")
message(STATUS "  SRC_DIR:             ${SRC_DIR}")
message(STATUS "  LIB_DIR:             ${LIB_DIR}")

message(STATUS "  INCLUDE_DIRECTORIES:")
get_property(include_dirs DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR} PROPERTY INCLUDE_DIRECTORIES)
foreach (dir ${include_dirs})
    message(STATUS "                       ${dir}")
endforeach ()

message(STATUS "</unreal-qt diagnostics>")
# </Diagnostics>

include(${CMAKE_CURRENT_LIST_DIR}/../cmake/QtLinuxDeployment.cmake)
