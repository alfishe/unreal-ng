# Autogen (AUTOMOC / AUTOUIC / AUTORCC) settings of every Qt target.
#
# moc without the compiler's own include folders (MinGW). AUTOMOC passes moc a target's include folders plus every
# folder of CMAKE_CXX_IMPLICIT_INCLUDE_DIRECTORIES (MinGW: libstdc++, gcc's and mingw64/include); moc then parses the
# standard headers our headers include, which it does not need: on the Windows build host (64 threads, MSYS2 gcc 16,
# Qt 6.9.3) a moc of unreal-qt's mainwindow.h took 3.1 s with them and 1.3 s without (MSVC's moc, whose system
# folders come from the environment, 1.25 s), and the output of all 182 unreal-qt headers was byte for byte the same.
# unreal-qt's autogen sat on the critical path of a build from the cache for 77 s (2026-11-29).
#
# The same variable keeps these folders off the compile lines when a target names one. An MSYS2 package's imported
# target does (OpenSSL::SSL did, C:/msys64/mingw64/include, while the core linked it); as a -isystem it breaks
# libstdc++'s #include_next
# (cstdlib: "stdlib.h: No such file"). So at the end of the root folder the imported targets it can see lose the
# compiler's folders from their include folders: the compiler searches them anyway, the compile lines stay as
# before. An imported target of a subfolder is not visible from here: one that names mingw64/include breaks the
# MinGW build at once with that error; drop the folder there (unreal_drop_compiler_includes(<target>)).
#
# Included by the root CMakeLists.txt and by unreal-qt/CMakeLists.txt (its standalone build), after project() and
# before any target. -DUNREAL_MOC_SYSTEM_INCLUDES=ON keeps CMake's default.
include_guard(GLOBAL)

# Autogen does not wait for what its target depends on (AUTOGEN_ORIGIN_DEPENDS, default ON): moc reads our headers
# and the ones Qt and the libraries ship, none made by a build step of a dependency. With it ON, unreal-qt's moc
# waited for core, the catalogue tools and the copy of the runtime data (bin/.runtime-data.stamp, 28 s on MinGW in
# a new build folder), and unreal-qt's compiles for moc. A header a dependency generates at build time and a moc
# input includes needs AUTOGEN_TARGET_DEPENDS on that dependency.
set(CMAKE_AUTOGEN_ORIGIN_DEPENDS OFF)

# moc without the emulator's include folders (core/, its build folder's core/ and generated/). A Qt target that links
# core gets its ~35 include folders, and moc followed our headers' includes into the whole emulator: ~400 headers
# per moc of unreal-qt. moc needs none of them (macros it expands come from Qt and from -D), and with them the mocs
# hardly run in parallel: unreal-qt's autogen took 80 s with one moc at a time, 19 s with 8, 22.5 s with 32 (the
# default) and 6.8 s without these folders, with all 120 moc files byte for byte the same (Windows build host,
# MinGW, 2026-11-29). In a build it was the critical path: 42 s under load, its compiles waiting for it.
# A moc input that needs a macro from an emulator header shows as a changed moc file: name the folder in the
# target's AUTOMOC_INCLUDE_DIRECTORIES. Needs CMake 4.1 (AUTOMOC_INCLUDE_DIRECTORIES); older ones keep all folders.
# -DUNREAL_MOC_CORE_INCLUDES=ON keeps them too.
option(UNREAL_MOC_CORE_INCLUDES "Pass the emulator's include folders (core/) to moc" OFF)
if (NOT UNREAL_MOC_CORE_INCLUDES AND CMAKE_VERSION VERSION_GREATER_EQUAL 4.1)
    get_filename_component(_unreal_root "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
    set(_unreal_moc_skip)
    foreach (_dir "${_unreal_root}/core" "${CMAKE_BINARY_DIR}/core" "${CMAKE_BINARY_DIR}/generated")
        string(REGEX REPLACE "([][+.*?()^$|\\\\])" "\\\\\\1" _dir "${_dir}")
        list(APPEND _unreal_moc_skip "^${_dir}(/|$)")
    endforeach ()
    list(JOIN _unreal_moc_skip "|" UNREAL_MOC_SKIP_INCLUDES)
    set(UNREAL_MOC_SKIP_INCLUDES "${UNREAL_MOC_SKIP_INCLUDES}" CACHE INTERNAL "Include folders moc does not get")

    # Every AUTOMOC target of the build, once all exist (end of the top folder): the filter names the target, a
    # $<TARGET_PROPERTY:prop> without one is refused in autogen's context. A target that sets the property keeps it
    function(_unreal_moc_without_core dir)
        get_property(_targets DIRECTORY "${dir}" PROPERTY BUILDSYSTEM_TARGETS)
        foreach (_t IN LISTS _targets)
            get_property(_automoc TARGET ${_t} PROPERTY AUTOMOC)
            get_property(_set TARGET ${_t} PROPERTY AUTOMOC_INCLUDE_DIRECTORIES SET)
            if (_automoc AND NOT _set)
                set_property(TARGET ${_t} PROPERTY AUTOMOC_INCLUDE_DIRECTORIES
                    "$<FILTER:$<TARGET_PROPERTY:${_t},INCLUDE_DIRECTORIES>,EXCLUDE,${UNREAL_MOC_SKIP_INCLUDES}>")
            endif ()
        endforeach ()
        get_property(_subdirs DIRECTORY "${dir}" PROPERTY SUBDIRECTORIES)
        foreach (_sub IN LISTS _subdirs)
            _unreal_moc_without_core("${_sub}")
        endforeach ()
    endfunction()
    function(_unreal_moc_without_core_of_root)
        _unreal_moc_without_core("${CMAKE_SOURCE_DIR}")
    endfunction()
    cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL _unreal_moc_without_core_of_root)
endif ()

option(UNREAL_MOC_SYSTEM_INCLUDES "Pass the compiler's own include folders to moc (MinGW)" OFF)

if (NOT MINGW OR UNREAL_MOC_SYSTEM_INCLUDES)
    function(unreal_drop_compiler_includes)
    endfunction()
    return()
endif ()

set(UNREAL_COMPILER_INCLUDES)
foreach (_dir IN LISTS CMAKE_CXX_IMPLICIT_INCLUDE_DIRECTORIES CMAKE_C_IMPLICIT_INCLUDE_DIRECTORIES)
    file(REAL_PATH "${_dir}" _real)
    list(APPEND UNREAL_COMPILER_INCLUDES "${_real}")
endforeach ()
list(REMOVE_DUPLICATES UNREAL_COMPILER_INCLUDES)
set(UNREAL_COMPILER_INCLUDES "${UNREAL_COMPILER_INCLUDES}" CACHE INTERNAL "The compiler's own include folders")
set(CMAKE_CXX_IMPLICIT_INCLUDE_DIRECTORIES "")

# The compiler's own folders out of the targets' include folders (entries with generator expressions stay)
function(unreal_drop_compiler_includes)
    foreach (_target IN LISTS ARGN)
        foreach (_property INTERFACE_INCLUDE_DIRECTORIES INTERFACE_SYSTEM_INCLUDE_DIRECTORIES INCLUDE_DIRECTORIES)
            get_target_property(_dirs ${_target} ${_property})
            if (NOT _dirs)
                continue()
            endif ()
            set(_kept)
            foreach (_dir IN LISTS _dirs)
                set(_real "${_dir}")
                if (NOT _dir MATCHES "\\$<" AND IS_ABSOLUTE "${_dir}")
                    file(REAL_PATH "${_dir}" _real)
                endif ()
                if (NOT _real IN_LIST UNREAL_COMPILER_INCLUDES)
                    list(APPEND _kept "${_dir}")
                endif ()
            endforeach ()
            if (NOT "${_kept}" STREQUAL "${_dirs}")
                set_property(TARGET ${_target} PROPERTY ${_property} "${_kept}")
            endif ()
        endforeach ()
    endforeach ()
endfunction()

function(_unreal_drop_compiler_includes_of_root)
    get_property(_imported DIRECTORY "${CMAKE_SOURCE_DIR}" PROPERTY IMPORTED_TARGETS)
    unreal_drop_compiler_includes(${_imported})
endfunction()
cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL _unreal_drop_compiler_includes_of_root)
