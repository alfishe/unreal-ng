# The linker (UNREAL_LLD): lld instead of the system's ld for gcc and clang off Apple, in every build without LTO.
# GNU ld linked core-tests in 39 s and unreal-qt in 19 s on the Linux build host (88 threads, binutils 2.42), lld 18 in
# 7 and 1.7 s; mold was no faster than lld (2026-11-27). On by itself when the compiler links with -fuse-ld=lld (ld.lld
# on the PATH: Ubuntu's lld package, MSYS2's mingw64 bin); without lld the system's linker stays.
# Not on macOS: ld64.lld linked core-tests in the same 43 s as Apple's ld (the time goes to the objects' debug
# information there). Not with LTO: gcc's LTO needs its plugin in GNU ld, MSVC's /GL needs link.exe, and the release
# packages, the only LTO builds, keep the linker they were measured with. -DUNREAL_LLD=OFF keeps the system's linker.
# MSVC: lld-link (LLVM's, C:/Program Files/LLVM or Visual Studio's clang tools) instead of link.exe, CMake 3.29+
# (CMAKE_LINKER_TYPE): on the Windows build host (64 threads, MSVC 14.44, LLVM lld-link) core-tests linked in 9.5 s
# instead of 21-24 s, unreal-qt in 2.8 s instead of 7-12 s, every program of the build in 9-26 s instead of 42 s
# (2026-11-28).
# Included by the root CMakeLists.txt, unreal-qt/CMakeLists.txt and unreal-videowall/CMakeLists.txt, after Lto.cmake
# and before any target.
include_guard(GLOBAL)

option(UNREAL_LLD "Link with lld (gcc / clang off Apple, builds without LTO)" ON)

set(UNREAL_LLD_ACTIVE OFF)
if (UNREAL_LLD AND NOT APPLE AND NOT MSVC AND NOT (UNREAL_LTO AND UNREAL_LTO_SUPPORTED))
    include(CheckLinkerFlag)
    check_linker_flag(CXX "-fuse-ld=lld" UNREAL_LLD_WORKS)
    if (UNREAL_LLD_WORKS)
        add_link_options(-fuse-ld=lld)
        set(UNREAL_LLD_ACTIVE ON)
        message(STATUS "Linker: lld")
    else ()
        message(STATUS "Linker: the system's (lld not found)")
    endif ()
elseif (UNREAL_LLD AND MSVC AND SANITIZE)
    # cl's /fsanitize=address leaves its runtime to link.exe (/INFERASANLIBS): lld-link ends in undefined __asan_*
    message(STATUS "Linker: link.exe (SANITIZE=${SANITIZE})")
elseif (UNREAL_LLD AND MSVC AND NOT (UNREAL_LTO AND UNREAL_LTO_SUPPORTED) AND CMAKE_VERSION VERSION_GREATER_EQUAL 3.29)
    # CMake looks for lld-link on the PATH only; LLVM's installer does not put it there, a VS developer shell neither
    get_filename_component(_unreal_cl_dir "${CMAKE_CXX_COMPILER}" DIRECTORY)
    find_program(UNREAL_LLD_LINK NAMES lld-link
        HINTS "$ENV{ProgramFiles}/LLVM/bin" "${_unreal_cl_dir}/../../../../../Llvm/x64/bin"
        DOC "lld-link for MSVC builds (UNREAL_LLD)")
    if (UNREAL_LLD_LINK)
        set(CMAKE_LINKER_LLD "${UNREAL_LLD_LINK}")
        set(CMAKE_C_USING_LINKER_LLD "${UNREAL_LLD_LINK}")
        set(CMAKE_CXX_USING_LINKER_LLD "${UNREAL_LLD_LINK}")
        # try_compile gets CMAKE_LINKER_TYPE but links its checks with a bare "lld-link": put its folder on the
        # configure's PATH, or every check_include_file / check_cxx_source_compiles fails to link (drogon then finds
        # no std::filesystem). The build itself calls the full path
        get_filename_component(_unreal_lld_dir "${UNREAL_LLD_LINK}" DIRECTORY)
        file(TO_NATIVE_PATH "${_unreal_lld_dir}" _unreal_lld_dir)
        set(ENV{PATH} "${_unreal_lld_dir};$ENV{PATH}")
        set(CMAKE_LINKER_TYPE LLD)
        set(UNREAL_LLD_ACTIVE ON)
        message(STATUS "Linker: lld-link (${UNREAL_LLD_LINK})")
    else ()
        message(STATUS "Linker: link.exe (lld-link not found)")
    endif ()
endif ()
