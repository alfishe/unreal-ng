# unreal-runner: a Qt-free one-shot runner of the core (docs/emulator/tools/unreal-runner.md). It links the core only,
# not the automation planes: no servers, no ports, no Qt. The options and the run are a library the tests link too.

# Read by unrealrunner_add_tests, which runs in core/tests' scope
set(UNREAL_RUNNER_DIR ${CMAKE_CURRENT_SOURCE_DIR} CACHE INTERNAL "apps/unreal-runner")

add_library(unreal-runner-lib STATIC
    src/runneroptions.cpp
    src/runneroptions.h
    src/runner.cpp
    src/runner.h
)
target_include_directories(unreal-runner-lib
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_SOURCE_DIR}/core/src
        ${CMAKE_BINARY_DIR}/generated
)
target_link_libraries(unreal-runner-lib PUBLIC unrealng::core)
if (WIN32)
    target_link_libraries(unreal-runner-lib PUBLIC psapi)
endif ()

add_executable(unreal-runner src/main.cpp)
target_link_libraries(unreal-runner PRIVATE unreal-runner-lib)
if (WIN32)
    target_link_libraries(unreal-runner PRIVATE shell32)
endif ()
set_target_properties(unreal-runner PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
# configs/ and rom/ beside the binary
add_dependencies(unreal-runner runtime-data)

# The core's own warning flags (core/src/CMakeLists.txt): -Wall -Wextra -Werror on gcc / clang, the default on MSVC
if (NOT MSVC)
    foreach (target unreal-runner-lib unreal-runner)
        target_compile_options(${target} PRIVATE -Wall -Wextra -Werror)
    endforeach ()
endif ()

# The tests (apps/unreal-runner/tests): core/tests calls this once gtest exists, as for the other side test binaries
function(unrealrunner_add_tests)
    if (NOT TARGET gtest OR NOT TARGET unreal-runner-lib OR TARGET unreal-runner-tests)
        return()
    endif ()
    file(GLOB UNREAL_RUNNER_TEST_SOURCES CONFIGURE_DEPENDS ${UNREAL_RUNNER_DIR}/tests/*.cpp)
    add_executable(unreal-runner-tests EXCLUDE_FROM_ALL ${UNREAL_RUNNER_TEST_SOURCES})
    # gtest_main brings gtest (PUBLIC): naming both put libgtest.a twice on the line, and Apple ld warned about it
    target_link_libraries(unreal-runner-tests PRIVATE unreal-runner-lib gtest_main)
    target_include_directories(unreal-runner-tests PRIVATE ${UNREAL_RUNNER_DIR}/../../core/tests)  # TestPathHelper
    # No Qt here, also when the Qt front end's build (AUTOMOC on) adds core/tests
    set_target_properties(unreal-runner-tests PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin" AUTOMOC OFF)
    add_dependencies(unreal-runner-tests unreal-runner)  # the end-to-end tests start the binary
endfunction()
