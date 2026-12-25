# Compiler cache (UNREAL_CCACHE, on by default when ccache 4.8 or newer is installed). Two layers:
# - each checkout (a worktree, a clone) writes only to its own cache, scratch/ccache: removing the worktree removes
#   its cache, nothing else to clean. It serves the rebuilds in that checkout (after a merge of master, a new build
#   directory, other options); size UNREAL_CCACHE_SIZE
# - the master cache, read only (ccache 4.14 or newer): the own cache of the master worktree each host keeps,
#   scratch/wt-ccache-master, which tools/build/ccache-master.sh builds at github/master after landings. A new
#   worktree finds there everything master compiled, so its first build compiles only what it changed. Path:
#   UNREAL_CCACHE_MASTER_DIR (default: that worktree of the main checkout; a separate clone passes it); used when it
#   exists at configure time, and build.sh configures before every build
# Settings that let one checkout reuse what another compiled:
# - base_dir = the checkout's root: absolute paths in the command lines become relative, so the same file in
#   scratch/wt-a and scratch/wt-b hashes the same. UNREAL_CCACHE_BASE_DIR=OFF leaves it out, for a build whose checkout
#   path never changes and that compiles with PGO: GCC on Windows rejects the profile of objects compiled through
#   base_dir (coverage-mismatch), even when both passes go through ccache (the release CI's MinGW job)
# - hash_dir = false: the working directory stays out of the hash (with -g it is in by default); the debug info of a
#   reused object names the checkout that compiled it first
# - precompiled headers off (CMAKE_DISABLE_PRECOMPILE_HEADERS): a PCH holds the absolute paths of its headers and
#   ccache hashes its bytes, so a file compiled with one never hits in another checkout (core: about a third of all
#   compiles); ccache skipped those files altogether before. unreal_precompile_headers() below includes the header
#   in every source instead (-include, /FI), the same code as with the PCH
# - depend_mode = true: a miss runs the compiler once (the dependencies come from its -MD output), not the preprocessor
#   first and the compiler after
# They go on the launcher's command line (ccache KEY=VALUE compiler), above any ccache.conf. Before, ccache came from
# jsoncpp's CMakeLists.txt with none of these and one cache per user: 6-10 % hits on the build hosts.
# -DUNREAL_CCACHE=OFF compiles without it. Details: tools/build/README.md, section "Compiler cache".
# Included by the root CMakeLists.txt, unreal-qt/CMakeLists.txt and unreal-videowall/CMakeLists.txt, after project()
# and before any target.
include_guard(GLOBAL)

option(UNREAL_CCACHE "Compile through ccache when it is installed" ON)
set(UNREAL_CCACHE_SIZE "10G" CACHE STRING "Size of the checkout's own ccache (scratch/ccache)")
option(UNREAL_CCACHE_BASE_DIR "Relative paths for ccache (base_dir = the checkout): hits across checkouts" ON)

if (UNREAL_CCACHE)
    find_program(UNREAL_CCACHE_PROGRAM ccache)
    if (UNREAL_CCACHE_PROGRAM)
        execute_process(COMMAND "${UNREAL_CCACHE_PROGRAM}" --version OUTPUT_VARIABLE UNREAL_CCACHE_VERSION_TEXT
                        ERROR_QUIET OUTPUT_STRIP_TRAILING_WHITESPACE)
        string(REGEX MATCH "version ([0-9]+\\.[0-9]+)" _ "${UNREAL_CCACHE_VERSION_TEXT}")
        set(UNREAL_CCACHE_VERSION "${CMAKE_MATCH_1}")
    endif ()
    if (NOT UNREAL_CCACHE_PROGRAM)
        message(STATUS "ccache: not found, compiling without it")
    elseif (UNREAL_CCACHE_VERSION VERSION_LESS 4.8)
        # KEY=VALUE on the command line came with 4.8
        message(STATUS "ccache: ${UNREAL_CCACHE_VERSION} is older than 4.8, compiling without it")
    else ()
        get_filename_component(UNREAL_CCACHE_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
        # Configured through a symlink, the compile lines name the link's paths; ccache works in the real one (the
        # compiler's working directory), so base_dir does not make them relative and no compile hits the master cache,
        # which ccache-master.sh builds from the real path (Linux build host, 2026-12-18: 0 of 3919). build.sh and
        # test.sh configure from the real path; this is for a configure by hand or from an IDE. Not on Windows: there
        # the real path of a drive letter mapped to a folder is that folder, while both caches use the letter
        if (NOT WIN32)
            get_filename_component(_real "${UNREAL_CCACHE_ROOT}" REALPATH)
            if (NOT _real STREQUAL UNREAL_CCACHE_ROOT)
                message(WARNING "ccache: the checkout is configured through a symlink (${UNREAL_CCACHE_ROOT} is "
                                "${_real}): no compile hits the master cache. Configure from ${_real}, as "
                                "tools/build/build.sh does")
            endif ()
        endif ()
        set(UNREAL_CCACHE_LAUNCHER "${UNREAL_CCACHE_PROGRAM}")
        if (UNREAL_CCACHE_BASE_DIR)
            list(APPEND UNREAL_CCACHE_LAUNCHER "base_dir=${UNREAL_CCACHE_ROOT}")
        endif ()
        list(APPEND UNREAL_CCACHE_LAUNCHER
            "cache_dir=${UNREAL_CCACHE_ROOT}/scratch/ccache" "max_size=${UNREAL_CCACHE_SIZE}" "hash_dir=false"
            "depend_mode=true")
        set(CMAKE_DISABLE_PRECOMPILE_HEADERS ON)
        set(UNREAL_CCACHE_ACTIVE ON)

        # The master cache: scratch/wt-ccache-master of the main checkout (git's common directory is its .git)
        if (NOT DEFINED UNREAL_CCACHE_MASTER_DIR)
            execute_process(COMMAND git rev-parse --path-format=absolute --git-common-dir
                            WORKING_DIRECTORY "${UNREAL_CCACHE_ROOT}" OUTPUT_VARIABLE _common
                            ERROR_QUIET OUTPUT_STRIP_TRAILING_WHITESPACE)
            if (_common)
                get_filename_component(_main "${_common}/.." ABSOLUTE)
                set(UNREAL_CCACHE_MASTER_DIR "${_main}/scratch/wt-ccache-master/scratch/ccache")
            endif ()
        endif ()
        set(_master "")
        if (UNREAL_CCACHE_MASTER_DIR AND IS_DIRECTORY "${UNREAL_CCACHE_MASTER_DIR}"
            AND NOT UNREAL_CCACHE_MASTER_DIR STREQUAL "${UNREAL_CCACHE_ROOT}/scratch/ccache")
            if (UNREAL_CCACHE_VERSION VERSION_LESS 4.14)
                message(STATUS "ccache: ${UNREAL_CCACHE_VERSION} cannot read the master cache (4.14 can)")
            else ()
                file(TO_CMAKE_PATH "${UNREAL_CCACHE_MASTER_DIR}" _dir)
                string(REPLACE "%" "%25" _dir "${_dir}")
                string(REPLACE " " "%20" _dir "${_dir}")
                if (_dir MATCHES "^/")
                    set(_url "file:${_dir}")
                else ()
                    set(_url "file:///${_dir}")   # C:/...
                endif ()
                list(APPEND UNREAL_CCACHE_LAUNCHER "remote_storage=${_url} @layout=local read-only")
                set(_master ", master cache ${UNREAL_CCACHE_MASTER_DIR}")
            endif ()
        endif ()

        # Normal variables: they win over the cache entry jsoncpp's CMakeLists.txt forces to plain ccache
        foreach (lang C CXX OBJC OBJCXX)
            set(CMAKE_${lang}_COMPILER_LAUNCHER ${UNREAL_CCACHE_LAUNCHER})
        endforeach ()
        message(STATUS "ccache: ${UNREAL_CCACHE_VERSION}, own cache ${UNREAL_CCACHE_ROOT}/scratch/ccache${_master}")
        # Visual Studio's bundled ninja spends ~12 ms of its single thread per cache hit on the /showIncludes output
        # (ccache waits on the pipe meanwhile): about 4x MSYS2's or Qt's ninja, 61-82 s vs 53 s for a full build
        # from the cache on the Windows build host (2026-11-28). Only a hint: the ninja is the caller's choice
        # (its path may come in 8.3 form, C:/PROGRA~1/MICROS~2/...: Common7/IDE keeps its name)
        string(TOLOWER "${CMAKE_MAKE_PROGRAM}" _unreal_make_program)
        if (MSVC AND CMAKE_GENERATOR MATCHES "Ninja" AND _unreal_make_program MATCHES "/common7/ide/")
            message(STATUS "ccache: Visual Studio's ninja is slow on cache hits; a faster one: "
                           "-DCMAKE_MAKE_PROGRAM=C:/msys64/mingw64/bin/ninja.exe or C:/Qt/Tools/Ninja/ninja.exe")
        endif ()
    endif ()
endif ()

# A target's precompiled header, or with ccache the same header included first in each of its C++ sources
function(unreal_precompile_headers target header)
    if (UNREAL_CCACHE_ACTIVE)
        if (MSVC)
            target_compile_options(${target} PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:/FI${header}>")
        else ()
            target_compile_options(${target} PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:SHELL:-include ${header}>")
        endif ()
    else ()
        target_precompile_headers(${target} PRIVATE ${header})
    endif ()
endfunction()
