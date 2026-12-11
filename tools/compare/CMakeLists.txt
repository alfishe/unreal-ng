# unreal-ssim and unreal-wavcmp: offline picture / sound comparison (docs/inprogress/2026-12-10-inspeccy-borrowings/
# 07-compare-tools.md). Ported from Inspeccy's companions (BSD 2-Clause, LICENSE-inspeccy here and beside the
# library). They compile the compare library's sources (core/src/common/compare/) and lodepng directly and link
# nothing of the emulator core. No -ffast-math: the exit codes are threshold decisions.

set(COMPARE_CORE ${CMAKE_SOURCE_DIR}/core/src)

add_library(unreal-compare STATIC
    ${COMPARE_CORE}/common/compare/ssim.cpp
    ${COMPARE_CORE}/common/compare/audiosimilarity.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/common/imageload.cpp
    ${COMPARE_CORE}/3rdparty/lodepng/lodepng.cpp)
target_include_directories(unreal-compare PUBLIC ${COMPARE_CORE} ${CMAKE_CURRENT_SOURCE_DIR}/common)

add_executable(unreal-ssim ssim/main.cpp)
add_executable(unreal-wavcmp wavcmp/main.cpp)
foreach (tool unreal-compare unreal-ssim unreal-wavcmp)
    if (MSVC)
        target_compile_options(${tool} PRIVATE /fp:precise)
    else ()
        target_compile_options(${tool} PRIVATE -Wall -Wextra -Werror)
    endif ()
endforeach ()
foreach (tool unreal-ssim unreal-wavcmp)
    target_link_libraries(${tool} PRIVATE unreal-compare)
    set_target_properties(${tool} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
endforeach ()
