# HdiutilCreate.cmake - make a compressed macOS disk image, retried.
#
# `hdiutil create` fails now and then with "Resource busy" when the disk image service or XProtect still holds the
# staging folder or a previous image (seen on GitHub's macOS runners: the release job lost its package that way). A
# few tries a few seconds apart get past it; a real error still fails after the last one.
#
# Usage (script mode, from a custom command):
#   ${CMAKE_COMMAND} -DVOLNAME=<name> -DSRCFOLDER=<dir> -DDMG=<file.dmg> -P cmake/HdiutilCreate.cmake

foreach(required VOLNAME SRCFOLDER DMG)
    if(NOT DEFINED ${required} OR "${${required}}" STREQUAL "")
        message(FATAL_ERROR "HdiutilCreate.cmake: ${required} is not set")
    endif()
endforeach()

set(attempts 5)
set(delay 5)
foreach(attempt RANGE 1 ${attempts})
    execute_process(
        COMMAND hdiutil create -volname "${VOLNAME}" -srcfolder "${SRCFOLDER}" -ov -format UDZO "${DMG}"
        RESULT_VARIABLE result
        OUTPUT_VARIABLE output
        ERROR_VARIABLE output
    )
    if(result EQUAL 0)
        message(STATUS "${output}")
        return()
    endif()
    message(STATUS "hdiutil create (try ${attempt} of ${attempts}) failed: ${output}")
    file(REMOVE "${DMG}")  # a half-written image would make the next try's -ov fight it
    if(attempt LESS attempts)
        execute_process(COMMAND sleep ${delay})
        math(EXPR delay "${delay} * 2")
    endif()
endforeach()
message(FATAL_ERROR "hdiutil create failed ${attempts} times: ${DMG}")
