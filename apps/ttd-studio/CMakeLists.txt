# TTD Studio (docs/inprogress/2026-12-02-ttd-studio): the visual editor of a time-travel recording, a WebSocket client
# of a running emulator (/api/v1/ws). Qt Widgets painted with QPainter; no link to the core.
cmake_minimum_required(VERSION 3.16.0)
include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/MacOSDeploymentTarget.cmake)
project(unreal-ttd-studio LANGUAGES CXX)

get_filename_component(ROOT_DIR ../../ ABSOLUTE BASE_DIR ${CMAKE_CURRENT_SOURCE_DIR})
include(${ROOT_DIR}/cmake/QtDiscovery.cmake)
include(${ROOT_DIR}/cmake/UnrealWarnings.cmake)
find_package(Qt6 REQUIRED COMPONENTS Widgets Network Svg)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC OFF)
set(CMAKE_AUTOUIC OFF)

if (NOT TARGET unreal-wsframe)
    add_subdirectory(${ROOT_DIR}/shared/websocket ${CMAKE_CURRENT_BINARY_DIR}/wsframe)
endif ()
if (NOT TARGET guicontrol-widgets)
    add_subdirectory(${ROOT_DIR}/guicontrol guicontrol)
endif ()

# The model and the views: one library for the program and its tests
add_library(ttd-studio-lib STATIC
    src/net/wsclient.cpp
    src/net/connection.cpp
    src/model/branches.cpp
    src/model/marks.cpp
    src/model/barriers.cpp
    src/model/inputs.cpp
    src/model/activity.cpp
    src/model/finder.cpp
    src/model/causechain.cpp
    src/model/memorymap.cpp
    src/model/watches.cpp
    src/model/session.cpp
    src/model/thumbnails.cpp
    src/widgets/theme.cpp
    src/widgets/timelineview.cpp
    src/widgets/transportbar.cpp
    src/widgets/panels.cpp
    src/widgets/palettepicker.cpp
    src/widgets/tageditor.cpp
    src/widgets/studiostyle.cpp
    src/widgets/hudoverlay.cpp
    src/widgets/findbar.cpp
    src/widgets/findpanel.cpp
    src/widgets/watchdialog.cpp
    src/widgets/prunedialog.cpp
    src/widgets/accessibility.cpp
    src/mainwindow.cpp
)
qt6_add_resources(TTD_STUDIO_RESOURCES ${CMAKE_CURRENT_SOURCE_DIR}/resources/studio.qrc)
target_sources(ttd-studio-lib PRIVATE ${TTD_STUDIO_RESOURCES})
target_include_directories(ttd-studio-lib PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
# Header-only: the CRT shape of a picture (emulator/video/displaygeometry.h), the same the emulator's window draws in
target_include_directories(ttd-studio-lib PRIVATE ${ROOT_DIR}/core/src)
target_link_libraries(ttd-studio-lib PUBLIC Qt6::Widgets Qt6::Network Qt6::Svg unreal-wsframe guicontrol-widgets)
unreal_warnings(ttd-studio-lib)

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
add_executable(unreal-ttd-studio src/main.cpp)
unreal_warnings(unreal-ttd-studio)
# The resources sit in a static library: the linker keeps them only when the program references their initializer
target_link_libraries(unreal-ttd-studio PRIVATE ttd-studio-lib)
qt6_add_resources(TTD_STUDIO_ICON_RESOURCES "${ROOT_DIR}/unreal-qt/resources/appicon.qrc")
target_sources(unreal-ttd-studio PRIVATE ${TTD_STUDIO_ICON_RESOURCES})

# unreal-ttd-studio-tests needs the gtest target, created later by core/tests: defined there through this function
set(TTD_STUDIO_DIR ${CMAKE_CURRENT_SOURCE_DIR} CACHE INTERNAL "unreal-ttd-studio source directory")
function(ttdstudio_add_tests)
    if (NOT TARGET gtest OR NOT TARGET ttd-studio-lib OR TARGET unreal-ttd-studio-tests)
        return()
    endif ()
    find_package(Qt6 REQUIRED COMPONENTS Test)
    file(GLOB TTD_STUDIO_TEST_SOURCES CONFIGURE_DEPENDS ${TTD_STUDIO_DIR}/tests/*.cpp)
    add_executable(unreal-ttd-studio-tests ${TTD_STUDIO_TEST_SOURCES})
    unreal_warnings(unreal-ttd-studio-tests)
    set_target_properties(unreal-ttd-studio-tests PROPERTIES AUTOMOC ON)
    target_link_libraries(unreal-ttd-studio-tests PRIVATE ttd-studio-lib Qt6::Test gtest)
    target_include_directories(unreal-ttd-studio-tests PRIVATE ${TTD_STUDIO_DIR}/../../core/tests)  # TestPathHelper
    target_include_directories(unreal-ttd-studio-tests PRIVATE ${TTD_STUDIO_DIR}/tests)
endfunction()
