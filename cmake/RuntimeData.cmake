# Runtime data (ROMs, symbols, configs, fonts, MIDI bank, boot, controller images, software profiles, Stream Deck themes
# and the test software its scenarios open) next to the executables.
# ONE target does the copy and every app depends on it: per-app POST_BUILD copies of the
# same folders into the shared bin/ run in parallel under ninja and race each other
# (copy_directory rewrites files another copy is reading) - an intermittent
# "Error copying file" that a rebuild hides.
# Included from core/src, which both the root build and the standalone unreal-qt build reach.
#
# The copy runs only when a source file changed (a stamp in bin/ depends on every file of the copied folders, globbed
# with CONFIGURE_DEPENDS, so an added file reruns it too). Every app waits for this target, so an unconditional copy sat
# on the critical path of every build: 8-14 s per build on Windows comparing or rewriting 86 MB and ~2900 files, 0.5 s on
# Linux (measured 2026-11-28). A file deleted from bin/ by hand comes back with the next change below data/, or at once
# after deleting the stamp, bin/.runtime-data.stamp.
if (TARGET runtime-data)
    return()
endif ()

get_filename_component(_runtime_data_root "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
set(_runtime_data "${_runtime_data_root}/data")
set(_runtime_bin "${CMAKE_BINARY_DIR}/bin")
set(_runtime_stamp "${_runtime_bin}/.runtime-data.stamp")

# data/<folder> -> bin/<folder> (testrom goes into rom)
set(_runtime_folders fonts configs rom testrom symbols midi boot controllers software streamdeck testsoft testtapes
    testsnapshots)

# Only the files that differ are written (CMake 3.26+), so a run after a one-file change is short
if (CMAKE_VERSION VERSION_GREATER_EQUAL 3.26)
    set(_copy copy_directory_if_different)
else ()
    set(_copy copy_directory)
endif ()

set(_runtime_inputs "${CMAKE_CURRENT_LIST_DIR}/ExtractConfigImages.cmake")
set(_runtime_commands)
foreach (_folder IN LISTS _runtime_folders)
    file(GLOB_RECURSE _files CONFIGURE_DEPENDS "${_runtime_data}/${_folder}/*")
    list(APPEND _runtime_inputs ${_files})
    set(_to "${_folder}")
    if (_folder STREQUAL "testrom")
        set(_to "rom")
    endif ()
    list(APPEND _runtime_commands COMMAND ${CMAKE_COMMAND} -E ${_copy} "${_runtime_data}/${_folder}" "${_runtime_bin}/${_to}")
    if (_folder STREQUAL "configs")
        # The media the shipped configs name (the Next SD card folder, the packed disk images)
        list(APPEND _runtime_commands
            COMMAND ${CMAKE_COMMAND} "-DDEST=${_runtime_bin}/configs" -P "${CMAKE_CURRENT_LIST_DIR}/ExtractConfigImages.cmake")
    endif ()
endforeach ()
# ExtractConfigImages.cmake copies the Next boot card from testdata/
file(GLOB_RECURSE _files CONFIGURE_DEPENDS "${_runtime_data_root}/testdata/machines/zxnext/card/*")
list(APPEND _runtime_inputs ${_files})

add_custom_command(OUTPUT "${_runtime_stamp}"
    ${_runtime_commands}
    COMMAND ${CMAKE_COMMAND} -E touch "${_runtime_stamp}"
    DEPENDS ${_runtime_inputs}
    COMMENT "Copying runtime resource files to output directory"
    VERBATIM
)
add_custom_target(runtime-data DEPENDS "${_runtime_stamp}")
