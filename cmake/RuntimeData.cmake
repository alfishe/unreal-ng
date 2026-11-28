# Runtime data (ROMs, symbols, configs, fonts, MIDI bank, boot, controller images, software profiles, Stream Deck themes
# and the test software its scenarios open) next to the executables.
# ONE target does the copy and every app depends on it: per-app POST_BUILD copies of the
# same folders into the shared bin/ run in parallel under ninja and race each other
# (copy_directory rewrites files another copy is reading) - an intermittent
# "Error copying file" that a rebuild hides.
# Included from core/src, which both the root build and the standalone unreal-qt build reach.
if (TARGET runtime-data)
    return()
endif ()

get_filename_component(_runtime_data_root "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
set(_runtime_data "${_runtime_data_root}/data")
set(_runtime_bin "${CMAKE_BINARY_DIR}/bin")

# Only the files that differ are written (CMake 3.26+): the target runs on every build and every app waits for it, and
# rewriting all of data/ (86 MB, ~2900 files) took 8-14 s per build on Windows, 0.5 s on Linux (measured 2026-11-28)
if (CMAKE_VERSION VERSION_GREATER_EQUAL 3.26)
    set(_copy copy_directory_if_different)
else ()
    set(_copy copy_directory)
endif ()

add_custom_target(runtime-data
    COMMAND ${CMAKE_COMMAND} -E ${_copy} "${_runtime_data}/fonts" "${_runtime_bin}/fonts"
    COMMAND ${CMAKE_COMMAND} -E ${_copy} "${_runtime_data}/configs" "${_runtime_bin}/configs"
    COMMAND ${CMAKE_COMMAND} "-DDEST=${_runtime_bin}/configs" -P "${CMAKE_CURRENT_LIST_DIR}/ExtractConfigImages.cmake"
    COMMAND ${CMAKE_COMMAND} -E ${_copy} "${_runtime_data}/rom" "${_runtime_bin}/rom"
    COMMAND ${CMAKE_COMMAND} -E ${_copy} "${_runtime_data}/testrom" "${_runtime_bin}/rom"
    COMMAND ${CMAKE_COMMAND} -E ${_copy} "${_runtime_data}/symbols" "${_runtime_bin}/symbols"
    COMMAND ${CMAKE_COMMAND} -E ${_copy} "${_runtime_data}/midi" "${_runtime_bin}/midi"
    COMMAND ${CMAKE_COMMAND} -E ${_copy} "${_runtime_data}/boot" "${_runtime_bin}/boot"
    COMMAND ${CMAKE_COMMAND} -E ${_copy} "${_runtime_data}/controllers" "${_runtime_bin}/controllers"
    COMMAND ${CMAKE_COMMAND} -E ${_copy} "${_runtime_data}/software" "${_runtime_bin}/software"
    COMMAND ${CMAKE_COMMAND} -E ${_copy} "${_runtime_data}/streamdeck" "${_runtime_bin}/streamdeck"
    # The test software the deck's scenarios open as "$data/..." (the folder holding streamdeck/)
    COMMAND ${CMAKE_COMMAND} -E ${_copy} "${_runtime_data}/testsoft" "${_runtime_bin}/testsoft"
    COMMAND ${CMAKE_COMMAND} -E ${_copy} "${_runtime_data}/testtapes" "${_runtime_bin}/testtapes"
    COMMAND ${CMAKE_COMMAND} -E ${_copy} "${_runtime_data}/testsnapshots" "${_runtime_bin}/testsnapshots"
    COMMENT "Copying runtime resource files to output directory"
)
