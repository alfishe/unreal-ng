cmake_minimum_required(VERSION 3.16.0)

message(">> unreal-videowall CMakeLists.txt")

# Project named 'unreal-videowall' on C++
# Minimum macOS version (must precede project(); shared with the root build)
include(${CMAKE_CURRENT_LIST_DIR}/../cmake/MacOSDeploymentTarget.cmake)

project(unreal-videowall LANGUAGES CXX)

# The build tools of the other roots, before any target: LTO (off by default), the linker (lld) and the compiler cache.
# A no-op under the root CMakeLists.txt (include_guard), which has included them already
include(${CMAKE_CURRENT_LIST_DIR}/../cmake/Lto.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/../cmake/Linker.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/../cmake/Ccache.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/../cmake/UnrealWarnings.cmake)

# Define automation options - use defaults if not already set by parent CMakeLists.txt
if (NOT DEFINED ENABLE_AUTOMATION)
    option(ENABLE_AUTOMATION "Enable automation features" ON)
endif()
if (NOT DEFINED ENABLE_LUA_AUTOMATION)
    option(ENABLE_LUA_AUTOMATION "Enable Lua automation" OFF)
endif()
if (NOT DEFINED ENABLE_PYTHON_AUTOMATION)
    option(ENABLE_PYTHON_AUTOMATION "Enable Python automation" OFF)
endif()
if (NOT DEFINED ENABLE_WEBAPI_AUTOMATION)
    option(ENABLE_WEBAPI_AUTOMATION "Enable WebAPI automation" ON)
endif()
if (NOT DEFINED ENABLE_CLI_AUTOMATION)
    option(ENABLE_CLI_AUTOMATION "Enable CLI automation" ON)
endif()
if (NOT DEFINED ENABLE_DEZOG_AUTOMATION)
    option(ENABLE_DEZOG_AUTOMATION "Enable DeZog (DZRP) debug server automation" ON)
endif()

# Recording support - use parent setting if defined
if (NOT DEFINED ENABLE_RECORDING)
    option(ENABLE_RECORDING "Enable audio/video recording support" ON)
endif()

# C++20, as the root CMakeLists.txt sets it for the whole tree: the core needs it when unreal-videowall/ is the root
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# MSVC: Define WIN32_LEAN_AND_MEAN and NOMINMAX to prevent winsock header conflicts
if(MSVC)
    add_definitions(-DWIN32_LEAN_AND_MEAN -DNOMINMAX)
endif()

if (CMAKE_VERSION VERSION_LESS "3.7.0")
    set(CMAKE_INCLUDE_CURRENT_DIR ON)
endif ()

# Set paths
get_filename_component(ROOT_DIR ../ ABSOLUTE BASE_DIR ${CMAKE_CURRENT_SOURCE_DIR})
set (SOURCE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/src)

# Include CMake helper functions file
include(${ROOT_DIR}/cmake/func.cmake)

# Build fingerprint (generated/emulator/buildinfo.h, cmake/BuildInfo.cmake) when unreal-videowall/ is the root: core
# and automation include it
if (CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    set(UNREAL_BUILD_VERSION "1.0.0")
    include(${ROOT_DIR}/cmake/BuildInfo.cmake)
endif ()

# Core library first (skip if the target exists from a parent build): automation's subprojects (DeZog's adapter,
# ZEsarUX) build their emulator-bound parts only when unrealng::core already exists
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

# Add recording library if enabled (skip if target already exists from parent build)
if (ENABLE_RECORDING)
    if (NOT TARGET unrealng::recording)
        add_subdirectory("${ROOT_DIR}/core/recording" recording)
    endif()
endif()

# Use the same discovery rules in suite and standalone builds.
include(${ROOT_DIR}/cmake/QtDiscovery.cmake)

# Qt specific settings
find_package(Qt6 REQUIRED COMPONENTS Widgets OpenGL OpenGLWidgets)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC OFF)
set(CMAKE_AUTOUIC OFF)
add_definitions( ${QT_DEFINITIONS} )
include_directories( ${CMAKE_BINARY_DIR} )

# Default to Release mode
if (NOT CMAKE_BUILD_TYPE)
    set (CMAKE_BUILD_TYPE Release)
endif ()

# Resolve base paths for Core library
get_filename_component(CORE_LIBRARY_PATH
    "${CMAKE_CURRENT_LIST_DIR}/../core"
    ABSOLUTE
)
message("CORE_LIBRARY_PATH: ${CORE_LIBRARY_PATH}")

# Set include paths for compiler
include_directories(
    ${SOURCE_DIR}/
)

# All sources in /src and subfolders will be compiled
file (GLOB_RECURSE CPP_FILES ${SOURCE_DIR}/*.cpp)
EXCLUDE_FILES_FROM_DIR_IN_LIST("${CPP_FILES}" "/build/" FALSE OUTVAR CPP_FILES)
EXCLUDE_FILES_FROM_DIR_IN_LIST("${CPP_FILES}" "/CMakeFiles/" FALSE OUTVAR CPP_FILES)
# The wall's recorder and its Record panel are the core's encoders: out without them
if (NOT ENABLE_RECORDING)
    list(FILTER CPP_FILES EXCLUDE REGEX ".*/videowall/VideowallRecorder\\.cpp$")
    list(FILTER CPP_FILES EXCLUDE REGEX ".*/videowall/VideowallRecordingWidget\\.cpp$")
endif ()
set (SOURCES ${CPP_FILES})
message("CPP_FILES:${CPP_FILES}")

# Put binary to /bin subfolder
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

# Create the executable
# macOS bundle icon: registered as a bundle resource so CMake places it in
# Contents/Resources at build time (matches MACOSX_BUNDLE_ICON_FILE below).
set(APP_ICON_MACOS "")
if (APPLE)
    set(APP_ICON_MACOS "${CMAKE_CURRENT_SOURCE_DIR}/install/macos/videowall.icns")
    set_source_files_properties(${APP_ICON_MACOS} PROPERTIES MACOSX_PACKAGE_LOCATION "Resources")
endif ()

add_executable(${PROJECT_NAME} ${CPP_FILES} ${APP_ICON_MACOS})
unreal_warnings(${PROJECT_NAME})

# Application icon as a Qt resource (window / taskbar icon on Windows and Linux).
# AUTORCC is off, so the .qrc is compiled explicitly.
qt6_add_resources(APP_ICON_RESOURCES "${CMAKE_CURRENT_SOURCE_DIR}/resources/appicon.qrc")
target_sources(${PROJECT_NAME} PRIVATE ${APP_ICON_RESOURCES})

# Set common target properties
target_include_directories(${PROJECT_NAME} PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_CURRENT_BINARY_DIR}"  # For any generated headers
    "${ROOT_DIR}/core/src"
    "${ROOT_DIR}/core"
    "${ROOT_DIR}/core/automation"
    "${ROOT_DIR}/core/recording/src"
    "${ROOT_DIR}/unreal-qt/src"
    "${ROOT_DIR}/unreal-qt/src/debugger/widgets"
)

if (ENABLE_RECORDING)
    target_compile_definitions(${PROJECT_NAME} PRIVATE ENABLE_RECORDING)
endif()

# Add automation include directories if enabled
if (ENABLE_AUTOMATION)
    target_compile_definitions(${PROJECT_NAME} PRIVATE ENABLE_AUTOMATION)

    target_compile_definitions(${PROJECT_NAME} PRIVATE
        $<$<BOOL:${ENABLE_LUA_AUTOMATION}>:ENABLE_LUA_AUTOMATION>
        $<$<BOOL:${ENABLE_PYTHON_AUTOMATION}>:ENABLE_PYTHON_AUTOMATION>
        $<$<BOOL:${ENABLE_WEBAPI_AUTOMATION}>:ENABLE_WEBAPI_AUTOMATION>
        $<$<BOOL:${ENABLE_CLI_AUTOMATION}>:ENABLE_CLI_AUTOMATION>
        $<$<BOOL:${ENABLE_DEZOG_AUTOMATION}>:ENABLE_DEZOG_AUTOMATION>
    )
endif ()

# Debug configuration
if (CMAKE_BUILD_TYPE MATCHES Debug)
    message(STATUS "CMAKE_BUILD_TYPE:${CMAKE_BUILD_TYPE} - defining '_DEBUG'")
    target_compile_definitions(${PROJECT_NAME} PRIVATE _DEBUG)
endif ()

# Add include paths
target_include_directories(${PROJECT_NAME} PRIVATE
    ${CORE_LIBRARY_PATH}/src/common
    ${CORE_LIBRARY_PATH}/src/emulator
)

# Link all dependencies
if (APPLE)
    target_link_directories(${PROJECT_NAME} PRIVATE /usr/lib)
    # CoreAudio: direct AudioObject property listener for device nominal
    # sample-rate changes (AppSoundManager nominal-rate watch)
    set(common_libraries iconv "-framework CoreAudio")
    find_package(Threads REQUIRED)
elseif (UNIX AND NOT APPLE)
    set(common_libraries -static-libstdc++)
    find_package(Threads REQUIRED)
endif ()

# Configure automation if enabled
if (INCLUDE_AUTOMATION)
    # Link with appropriate libraries
    # Recording is self-contained - no circular dependency with core
    target_link_libraries(${PROJECT_NAME} PRIVATE
        ${common_libraries}
        Qt6::Widgets
        Qt6::OpenGL
        Qt6::OpenGLWidgets
        unrealng::automation  # brings core (and recording) in as PUBLIC deps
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
        Qt6::Widgets
        Qt6::OpenGL
        Qt6::OpenGLWidgets
        unrealng::core  # brings recording in as a PUBLIC dependency
        Threads::Threads
    )
endif ()

# The GUI control plane (guicontrol/): the host the video wall serves its window and tile grid through
if (NOT TARGET guicontrol-widgets)
    add_subdirectory("${ROOT_DIR}/guicontrol" guicontrol)
endif ()
target_link_libraries(${PROJECT_NAME} PRIVATE guicontrol-widgets)

# Debug output
message(STATUS "Binary: ${CMAKE_BINARY_DIR}/${PROJECT_NAME}")

# Diagnostics
message(STATUS "<unreal-videowall diagnostics>")
message(STATUS "Options:")
message(STATUS "  ENABLE_AUTOMATION: ${ENABLE_AUTOMATION}")
message(STATUS "  ENABLE_CLI_AUTOMATION: ${ENABLE_CLI_AUTOMATION}")
message(STATUS "Settings:")
message(STATUS "  PROJECT_NAME: ${PROJECT_NAME}")
message(STATUS "</unreal-videowall diagnostics>")

# ========================================
# Post-build: Copy all required resource files
# ========================================
# Copy fonts, configuration, and ROM files needed for emulator operation
# This matches the setup from unreal-qt for consistency

# Define data paths
set(DATA_PATH "${ROOT_DIR}/data")

# Runtime resources are copied once by the shared runtime-data target (root CMakeLists.txt)
add_dependencies(${PROJECT_NAME} runtime-data)

message(STATUS "Post-build: Will copy resources from ${DATA_PATH} to ${CMAKE_RUNTIME_OUTPUT_DIRECTORY}")
message(STATUS "  - Fonts: ${DATA_PATH}/fonts")
message(STATUS "  - Config: ${CONFIG_FILE}")
message(STATUS "  - ROM: ${DATA_PATH}/rom and ${DATA_PATH}/testrom")

# ======================================================
# Installer Configuration
# ======================================================

# Include CPack for packaging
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
        HINTS "${QT_INSTALL_PATH}/bin" "${QT_FOUND_PATH}/bin"
    )
    
    # Create a custom target for macOS packaging
    set(VIDEOWALL_STAGING_DIR "${CMAKE_BINARY_DIR}/packages/VideoWall-Staging")
    add_custom_target(package_videowall_macos
        # 1. Staging Setup
        COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_BINARY_DIR}/packages"
        COMMAND ${CMAKE_COMMAND} -E remove_directory "${VIDEOWALL_STAGING_DIR}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${VIDEOWALL_STAGING_DIR}"
        
        # 2. Copy App Bundle (preserving symlinks)
        COMMAND cp -a "${CMAKE_BINARY_DIR}/bin/unreal-videowall.app" "${VIDEOWALL_STAGING_DIR}/Video Wall.app"
        
        # 3. Deploy Qt frameworks
        COMMAND "${MACDEPLOYQT_EXECUTABLE}" "${VIDEOWALL_STAGING_DIR}/Video Wall.app" -always-overwrite
        
        # 4. Sign with hardened runtime and entitlements
        COMMAND codesign --force --deep --options runtime --entitlements "${ROOT_DIR}/install/macos/entitlements.plist" --sign - "${VIDEOWALL_STAGING_DIR}/Video Wall.app"
        
        # 5. Create DMG from staging
        COMMAND ${CMAKE_COMMAND} "-DVOLNAME=UnrealNG-VideoWall" "-DSRCFOLDER=${VIDEOWALL_STAGING_DIR}" "-DDMG=${CMAKE_BINARY_DIR}/packages/UnrealNG-VideoWall.dmg" -P "${CMAKE_CURRENT_LIST_DIR}/../cmake/HdiutilCreate.cmake"
        
        DEPENDS ${PROJECT_NAME}
        COMMENT "Creating individual macOS DMG package for Video Wall (signed with entitlements)"
    )
    
    # Create a macOS application bundle
    # Use custom Info.plist that disables state restoration to prevent crash
    # during the crash recovery dialog (before Qt/Cocoa fully initialize)
    set_target_properties(${PROJECT_NAME} PROPERTIES
        MACOSX_BUNDLE TRUE
        MACOSX_BUNDLE_BUNDLE_NAME "UnrealNG Video Wall"
        MACOSX_BUNDLE_BUNDLE_VERSION "${PACKAGE_VERSION}"
        MACOSX_BUNDLE_SHORT_VERSION_STRING "${PACKAGE_VERSION}"
        MACOSX_BUNDLE_ICON_FILE "videowall.icns"
        MACOSX_BUNDLE_GUI_IDENTIFIER "com.unrealng.videowall"
        MACOSX_BUNDLE_COPYRIGHT "Copyright © 2025 UnrealNG Team"
        MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/install/macos/Info.plist"
    )
    
    # Copy resources to bundle (the icon is a bundle source, see add_executable)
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
        # Bump the bundle mtime so Finder/Dock drop their cached icon for this path
        COMMAND touch "$<TARGET_BUNDLE_DIR:${PROJECT_NAME}>"
        COMMENT "Copying resources to Video Wall app bundle"
    )
endif()

# Windows specific packaging
if(WIN32)
    # Include the shared Windows Qt deployment module
    include(${ROOT_DIR}/cmake/WinDeployQt.cmake)
    setup_windows_qt_deployment(${PROJECT_NAME})

    # Windows RC file for the executable icon and version information
    configure_file("${CMAKE_CURRENT_SOURCE_DIR}/install/windows/app.rc.in"
                   "${CMAKE_CURRENT_BINARY_DIR}/app.rc" @ONLY)
    target_sources(${PROJECT_NAME} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/app.rc")
    
    # Create a custom target for Windows packaging
    add_custom_target(package_videowall_windows
        COMMAND ${CMAKE_COMMAND} -E echo "Building Windows package for Video Wall..."
        COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_BINARY_DIR}/packages/UnrealNG-VideoWall"
        COMMAND ${CMAKE_COMMAND} -E copy "${CMAKE_BINARY_DIR}/bin/${PROJECT_NAME}.exe" "${CMAKE_BINARY_DIR}/packages/UnrealNG-VideoWall/"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_BINARY_DIR}/bin/fonts" "${CMAKE_BINARY_DIR}/packages/UnrealNG-VideoWall/fonts"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_BINARY_DIR}/bin/rom" "${CMAKE_BINARY_DIR}/packages/UnrealNG-VideoWall/rom"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_BINARY_DIR}/bin/symbols" "${CMAKE_BINARY_DIR}/packages/UnrealNG-VideoWall/symbols"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_BINARY_DIR}/bin/midi" "${CMAKE_BINARY_DIR}/packages/UnrealNG-VideoWall/midi"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_BINARY_DIR}/bin/boot" "${CMAKE_BINARY_DIR}/packages/UnrealNG-VideoWall/boot"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_BINARY_DIR}/bin/configs" "${CMAKE_BINARY_DIR}/packages/UnrealNG-VideoWall/configs"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_BINARY_DIR}/bin/controllers" "${CMAKE_BINARY_DIR}/packages/UnrealNG-VideoWall/controllers"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_BINARY_DIR}/bin/software" "${CMAKE_BINARY_DIR}/packages/UnrealNG-VideoWall/software"
        COMMAND ${CMAKE_COMMAND} -E tar "cf" "${CMAKE_BINARY_DIR}/packages/UnrealNG-VideoWall-Windows.zip" "--format=zip" "--" "${CMAKE_BINARY_DIR}/packages/UnrealNG-VideoWall"
        DEPENDS ${PROJECT_NAME}
        COMMENT "Creating Windows package for Video Wall in ${CMAKE_BINARY_DIR}/packages"
    )
endif()

# Linux specific packaging
if(UNIX AND NOT APPLE)
    # Create a custom target for Linux packaging
    add_custom_target(package_videowall_linux
        COMMAND ${CMAKE_COMMAND} -E echo "Building Linux package for Video Wall..."
        COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_BINARY_DIR}/packages/unreal-videowall"
        COMMAND ${CMAKE_COMMAND} -E copy "${CMAKE_BINARY_DIR}/bin/unreal-videowall" "${CMAKE_BINARY_DIR}/packages/unreal-videowall/"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_BINARY_DIR}/bin/fonts" "${CMAKE_BINARY_DIR}/packages/unreal-videowall/fonts"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_BINARY_DIR}/bin/rom" "${CMAKE_BINARY_DIR}/packages/unreal-videowall/rom"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_BINARY_DIR}/bin/symbols" "${CMAKE_BINARY_DIR}/packages/unreal-videowall/symbols"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_BINARY_DIR}/bin/midi" "${CMAKE_BINARY_DIR}/packages/unreal-videowall/midi"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_BINARY_DIR}/bin/boot" "${CMAKE_BINARY_DIR}/packages/unreal-videowall/boot"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_BINARY_DIR}/bin/configs" "${CMAKE_BINARY_DIR}/packages/unreal-videowall/configs"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_BINARY_DIR}/bin/controllers" "${CMAKE_BINARY_DIR}/packages/unreal-videowall/controllers"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_BINARY_DIR}/bin/software" "${CMAKE_BINARY_DIR}/packages/unreal-videowall/software"
        # Desktop integration files in XDG layout (copy share/ into ~/.local/share or /usr/share)
        COMMAND ${CMAKE_COMMAND} -E copy "${CMAKE_CURRENT_SOURCE_DIR}/install/linux/unrealng-videowall.desktop" "${CMAKE_BINARY_DIR}/packages/unreal-videowall/share/applications/unrealng-videowall.desktop"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/install/linux/icons" "${CMAKE_BINARY_DIR}/packages/unreal-videowall/share/icons"
        COMMAND ${CMAKE_COMMAND} -E tar "cfz" "${CMAKE_BINARY_DIR}/packages/UnrealNG-VideoWall-Linux.tar.gz" "--" "${CMAKE_BINARY_DIR}/packages/unreal-videowall"
        DEPENDS ${PROJECT_NAME}
        COMMENT "Creating Linux package for Video Wall in ${CMAKE_BINARY_DIR}/packages"
    )
endif()

include(${CMAKE_CURRENT_LIST_DIR}/../cmake/QtLinuxDeployment.cmake)
