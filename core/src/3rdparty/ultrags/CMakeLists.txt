# ultrags — the Ultra GS sound card (PicoGUS firmware mode 8): the card's portable firmware code vendored from
# witchcraft2001/picogus (upstream/, see VENDORED.md) behind a C API with virtual time (include/, src/).
# No dependencies beyond the C / C++ standard library.
cmake_minimum_required(VERSION 3.14)
project(ultrags LANGUAGES C CXX)

# The enclosing projects declare LANGUAGES CXX only (core), so C is enabled here explicitly (as for zstd).
enable_language(C)

set(ULTRAGS_UPSTREAM ${CMAKE_CURRENT_SOURCE_DIR}/upstream/sw)

add_library(ultrags STATIC
    src/ultragscard.c
    upstream/sw/multifw/ug_catalog.c
    upstream/sw/ultrags/ug_config.c
    upstream/sw/ultrags/ug_memory.c
    upstream/sw/ultrags/ug_minimal.c
    upstream/sw/ultrags/ug_mod.c
    upstream/sw/ultrags/ug_opl.c
    upstream/sw/ultrags/ug_pcm.c
    upstream/sw/ultrags/ug_render.c
    upstream/sw/ultrags/ug_s3m.c
    upstream/sw/ultrags/ug_storage.c
    upstream/sw/ultrags/ug_store.c
    upstream/sw/ultrags/ug_stream.c
    upstream/sw/ultrags/ug_tracker.c
    upstream/sw/ultrags/media/um_flac.c
    upstream/sw/ultrags/media/um_mp3.c
    upstream/sw/ultrags/media/um_player.c
    upstream/sw/ultrags/media/um_source.c
    upstream/sw/ultrags/media/um_text.c
    upstream/sw/fatfs/source/ff.c
    upstream/sw/fatfs/source/ffunicode.c
    upstream/sw/opl/emu8950.c
    upstream/sw/opl/slot_render.cpp
)
set_target_properties(ultrags PROPERTIES
    C_STANDARD 11
    C_STANDARD_REQUIRED ON
    C_EXTENSIONS ON
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    POSITION_INDEPENDENT_CODE ON
)
target_include_directories(ultrags PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_include_directories(ultrags PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/shim
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/generated
    ${ULTRAGS_UPSTREAM}
    ${ULTRAGS_UPSTREAM}/ultrags
    ${ULTRAGS_UPSTREAM}/ultrags/media
    ${ULTRAGS_UPSTREAM}/fatfs/source
    ${CMAKE_CURRENT_SOURCE_DIR}/upstream/common
)
# The emu8950 profile of the upstream UltraGS build (sw/CMakeLists.txt)
target_compile_definitions(ultrags PRIVATE
    UG_ADLIB=1
    UG_MEDIA=1
    UG_MEDIA_FF=1
    UG_BUILD_ID="7bc87e969f6b81fc"
    USE_EMU8950_OPL=1
    EMU8950_ASM=1
    EMU8950_TLL_COMPACT=1
    EMU8950_NO_FLOAT=1
    EMU8950_NO_RATECONV=1
    EMU8950_NO_TIMER=1
    EMU8950_NO_TEST_FLAG=1
    EMU8950_ULTRAGS=1
    EMU8950_LINEAR=1
    EMU8950_SLOT_RENDER=1
    EMU8950_NO_WAVE_TABLE_MAP=1
    EMU8950_LINEAR_SKIP=1
    EMU8950_LINEAR_END_OF_NOTE_OPTIMIZATION=1
)
if (MSVC)
    # ug_msvc.h: the GCC builtins the vendored code uses. The level is /W1 with the vendored noise off.
    target_compile_options(ultrags PRIVATE
        "/FI${CMAKE_CURRENT_SOURCE_DIR}/shim/ug_msvc.h"
        /wd4018 /wd4101 /wd4146 /wd4201 /wd4244 /wd4267 /wd4996
    )
else()
    # The projects above build with -Werror; unused parameters and functions are how the upstream sources are.
    target_compile_options(ultrags PRIVATE -Wall -Wextra -Wno-unused-parameter -Wno-unused-function
        -Wno-unused-variable
        $<$<C_COMPILER_ID:Clang,AppleClang>:-Wno-microsoft-anon-tag>
        $<$<C_COMPILER_ID:GNU>:-Wno-misleading-indentation>
        $<$<C_COMPILER_ID:GNU>:-Wno-calloc-transposed-args>)
    # emu8950 wants the anonymous struct member of OPL_SLOT
    set_source_files_properties(upstream/sw/opl/emu8950.c upstream/sw/ultrags/ug_opl.c
        PROPERTIES COMPILE_OPTIONS "-fms-extensions")
    # Damaged files may overflow a sum: defined, wrong sound for one frame (as the upstream build)
    # (um_mp3.c includes libmad's sources, which compare int with unsigned int)
    set_source_files_properties(upstream/sw/ultrags/media/um_flac.c PROPERTIES COMPILE_OPTIONS "-fwrapv")
    set_source_files_properties(upstream/sw/ultrags/media/um_mp3.c
        PROPERTIES COMPILE_OPTIONS "-fwrapv;-Wno-sign-compare")
endif()
