# The project's own warning flags for targets outside core/src: unreal_warnings(<target>...) adds them PRIVATE.
# core/src sets the same flags for its directory (core/src/CMakeLists.txt, which explains the gcc exceptions).
#   gcc / clang: -Wall -Wextra -Werror
#   MSVC:        /W3 (no /WX: the zero-warnings rule is checked before landing). CMake adds no /W level of its own
#                (CMP0092), so without this MSVC builds at its default /W1
# Third-party code keeps its own level: call this for our targets only, never for a vendored library's.
# docs/guidelines/cross-platform-compatibility.md#warning-levels
# Every CMakeLists that calls it includes this file itself (unreal-qt and unreal-videowall are roots of their own);
# including it again only sets the same list and function again.

set(UNREAL_WARNINGS)
if (CMAKE_CXX_COMPILER_ID MATCHES "GNU")
    list(APPEND UNREAL_WARNINGS -Wall -Wextra -Werror -Wno-format-security -Werror=unused-result
         -Werror=format-security -Wno-error=deprecated-declarations)
    if (CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL 14 OR
        (CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL 13 AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64|ARM64)$"))
        list(APPEND UNREAL_WARNINGS -Wno-free-nonheap-object -Wno-stringop-overflow)
    endif ()
    if (CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL 14)
        list(APPEND UNREAL_WARNINGS -Wno-error=array-bounds)
    endif ()
elseif (CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    list(APPEND UNREAL_WARNINGS -Wall -Wextra -Werror)
elseif (MSVC)
    list(APPEND UNREAL_WARNINGS /W3)
endif ()

function(unreal_warnings)
    foreach (target IN LISTS ARGN)
        target_compile_options(${target} PRIVATE ${UNREAL_WARNINGS})
    endforeach ()
endfunction()
