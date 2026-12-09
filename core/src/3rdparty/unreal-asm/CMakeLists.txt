# unreal-asm - cross-assembler source library: codecs for ZX Spectrum assembler source formats (decode and encode),
# format conversion, dialect conversion plugins, symbols. Standard C++ only.
# Design: docs/inprogress/2026-10-05-unreal-asm/ (in the unreal-ng repository).
#
# Embedded use: add_subdirectory(3rdparty/unreal-asm) and link `unreal-asm`. Standalone:
#   cmake -S . -B build -G Ninja -DUNREAL_ASM_TESTS=ON && ninja -C build && ./build/unreal-asm-tests
cmake_minimum_required(VERSION 3.16)
project(unreal-asm LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Tests follow the emulator's TESTS switch when embedded; standalone they are opt-in
if (DEFINED TESTS)
    set(UNREAL_ASM_TESTS_DEFAULT ${TESTS})
else()
    set(UNREAL_ASM_TESTS_DEFAULT OFF)
endif()
option(UNREAL_ASM_TESTS "Build unreal-asm-tests" ${UNREAL_ASM_TESTS_DEFAULT})
set(UNREAL_ASM_GOOGLETEST_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../../../lib/googletest" CACHE PATH "GoogleTest sources")
# Benchmarks follow the emulator's BENCHMARKS switch when embedded (on every configure); standalone they are opt-in
if (DEFINED BENCHMARKS)
    set(UNREAL_ASM_BENCHMARKS ${BENCHMARKS})
else()
    option(UNREAL_ASM_BENCHMARKS "Build unreal-asm-benchmarks" OFF)
endif()
set(UNREAL_ASM_BENCHMARK_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../../../lib/benchmark" CACHE PATH "Google Benchmark sources")

if (MSVC)
    set(UNREAL_ASM_WARNINGS /W4)
else()
    set(UNREAL_ASM_WARNINGS -Wall -Wextra -Wpedantic)
endif()

add_library(unreal-asm STATIC
    src/encoding/codepages.cpp
    src/encoding/codepagetables.cpp
    src/encoding/detectors.cpp
    src/core/document.cpp
    src/core/registry.cpp
    src/codecs/text/textcodec.cpp
    src/codecs/sjasmplus/sjasmpluscodec.cpp
    src/codecs/tasm/tasmtokens.cpp
    src/codecs/tasm/tasmcodec.cpp
    src/codecs/alasm/alasmtokens.cpp
    src/codecs/alasm/alasmcodec.cpp
    src/codecs/zxasm/zxasmcodec.cpp
    src/codecs/storm/stormcodec.cpp
    src/codecs/masm/masmcodec.cpp
    src/codecs/gens/genscodec.cpp
    src/codecs/asm80/asm80codec.cpp
    src/codecs/pasmo/pasmocodec.cpp
    src/codecs/z80asm/z80asmcodec.cpp
    src/codecs/zasm/zasmcodec.cpp
    src/codecs/fantasm/fantasmcodec.cpp
    src/codecs/zmac/zmaccodec.cpp
    src/codecs/rasm/rasmcodec.cpp
    src/codecs/specasm/specasmcodec.cpp
    src/codecs/odin/odincodec.cpp
    src/codecs/prometheus/prometheuscodec.cpp
    src/codecs/prometheus/prometheustable.cpp
    src/codecs/lasergenius/lasergeniuscodec.cpp
    src/codecs/pasm/pasmcodec.cpp
    src/codecs/zeus/zeuscodec.cpp
    src/codecs/xas/xascodec.cpp
    src/ir/expr.cpp
    src/core/dialects.cpp
    src/dialects/common/z80.cpp
    src/dialects/common/macros.cpp
    src/dialects/common/characters.cpp
    src/dialects/common/definitions.cpp
    src/dialects/storm/stormfrontend.cpp
    src/dialects/zxasm/zxasmfrontend.cpp
    src/dialects/xas/xasfrontend.cpp
    src/dialects/tasm/tasmfrontend.cpp
    src/dialects/masm/masmfrontend.cpp
    src/dialects/alasm/alasmfrontend.cpp
    src/dialects/alasm/alasmbackend.cpp
    src/dialects/xas/xasbackend.cpp
    src/dialects/storm/stormbackend.cpp
    src/dialects/tasm/tasmbackend.cpp
    src/dialects/zxasm/zxasmbackend.cpp
    src/dialects/masm/masmbackend.cpp
    src/dialects/gens/gensbackend.cpp
    src/dialects/zeus/zeusbackend.cpp
    src/dialects/lasergenius/lasergeniusbackend.cpp
    src/dialects/prometheus/prometheusbackend.cpp
    src/dialects/pasm/pasmbackend.cpp
    src/dialects/common/chainwriter.cpp
    src/dialects/common/retrowriter.cpp
    src/dialects/sjasmplus/sjasmplusproject.cpp
    src/dialects/gens/gensfrontend.cpp
    src/dialects/asm80/asm80frontend.cpp
    src/dialects/common/textexpr.cpp
    src/dialects/common/textfrontend.cpp
    src/dialects/pasmo/pasmofrontend.cpp
    src/dialects/z88dk/z80asmfrontend.cpp
    src/dialects/zasm/zasmfrontend.cpp
    src/dialects/fantasm/fantasmfrontend.cpp
    src/dialects/zmac/zmacfrontend.cpp
    src/dialects/rasm/rasmbackend.cpp
    src/dialects/rasm/rasmfrontend.cpp
    src/dialects/rasm/engine/rasmdata.cpp
    src/dialects/rasm/engine/rasminstructions.cpp
    src/dialects/rasm/engine/rasmprepro.cpp
    src/dialects/rasm/engine/rasmexpr.cpp
    src/dialects/rasm/engine/rasmassemble.cpp
    src/dialects/rasm/engine/rasmdirectives.cpp
    src/dialects/rasm/engine/rasmdirectives2.cpp
    src/dialects/rasm/engine/rasmassembly.cpp
    src/dialects/specasm/specasmfrontend.cpp
    src/dialects/odin/odinfrontend.cpp
    src/dialects/zasm/zasmcompound.cpp
    src/dialects/prometheus/prometheusfrontend.cpp
    src/dialects/lasergenius/lasergeniusfrontend.cpp
    src/dialects/pasm/pasmfrontend.cpp
    src/dialects/sjasmplus/sjasmplusbackend.cpp
    src/dialects/common/classicbackend.cpp
    src/dialects/pasmo/pasmobackend.cpp
    src/dialects/z88dk/z88dkbackend.cpp
    src/dialects/sjasmplus/sjasmplusfrontend.cpp
    src/dialects/sjasmplus/sjasmpluslower.cpp
    src/dialects/zeus/zeusfrontend.cpp
    src/containers/trdos.cpp
    src/containers/tape.cpp
    src/containers/snapshot.cpp
    src/containers/inflate.cpp
    src/symbols/model/symbol.cpp
    src/symbols/model/symbolindex.cpp
    src/symbols/model/symbolstore.cpp
    src/symbols/io/json.cpp
    src/symbols/codecs/native/nativecodec.cpp
    src/symbols/codecs/text/textlines.cpp
    src/symbols/codecs/labelfiles/labelfilecodecs.cpp
    src/symbols/codecs/text/tokenizer.cpp
    src/symbols/codecs/crossasm/crossasmcodecs.cpp
    src/symbols/codecs/script/scriptcodecs.cpp
    src/symbols/codecs/skoolkit/skoolkitcodecs.cpp
    src/symbols/model/namerules.cpp
    src/symbols/registry.cpp
    src/layout/z80size.cpp
    src/layout/layout.cpp
    src/symbols/fromsource/fromsource.cpp
    src/symbols/fromsource/project.cpp
    src/symbols/live/live.cpp
    src/symbols/bundles/bundles.cpp
    src/debuginfo/module.cpp
    src/debuginfo/sld.cpp
    src/debuginfo/listing.cpp
    src/sync/reader.cpp
    src/sync/session.cpp
    src/compress/compress.cpp
    src/compress/rasmcrunchers.cpp
)
target_include_directories(unreal-asm PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_include_directories(unreal-asm PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
# rasm data helpers reproduce rasm's floating point bit for bit: no implicit fused multiply-add (the explicit std::fma
# calls are where rasm's reference build fuses)
set_source_files_properties(src/dialects/rasm/engine/rasmdata.cpp PROPERTIES
    COMPILE_OPTIONS "$<IF:$<CXX_COMPILER_ID:MSVC>,/fp:precise,-ffp-contract=off>")
# The project's warnings for its C++; the C sources are the vendored compressors below
target_compile_options(unreal-asm PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${UNREAL_ASM_WARNINGS}>)

# rasm's crunchers (include/unrealasm/compress.h, src/compress/): the compressor sources rasm 3.3.x links, unmodified,
# each with its LICENSE. lz4unit.c and exomizerunit.c compile rasm's single-file lz4.h and exomizer.h (renaming
# their external symbols); libdivsufsort is the one copy apultra, lzsa and salvador share, as in rasm's makefile.
set(UNREAL_ASM_COMPRESS_DIR ${CMAKE_CURRENT_SOURCE_DIR}/src/compress)
set(UNREAL_ASM_COMPRESS_C_SOURCES
    ${UNREAL_ASM_COMPRESS_DIR}/lz4/lz4unit.c
    ${UNREAL_ASM_COMPRESS_DIR}/exomizer/exomizerunit.c
    ${UNREAL_ASM_COMPRESS_DIR}/salvador/expand.c
    ${UNREAL_ASM_COMPRESS_DIR}/salvador/matchfinder.c
    ${UNREAL_ASM_COMPRESS_DIR}/salvador/shrink.c
    ${UNREAL_ASM_COMPRESS_DIR}/apultra/expand.c
    ${UNREAL_ASM_COMPRESS_DIR}/apultra/matchfinder.c
    ${UNREAL_ASM_COMPRESS_DIR}/apultra/shrink.c
    ${UNREAL_ASM_COMPRESS_DIR}/lzsa/dictionary.c
    ${UNREAL_ASM_COMPRESS_DIR}/lzsa/expand_block_v1.c
    ${UNREAL_ASM_COMPRESS_DIR}/lzsa/expand_block_v2.c
    ${UNREAL_ASM_COMPRESS_DIR}/lzsa/expand_context.c
    ${UNREAL_ASM_COMPRESS_DIR}/lzsa/expand_inmem.c
    ${UNREAL_ASM_COMPRESS_DIR}/lzsa/frame.c
    ${UNREAL_ASM_COMPRESS_DIR}/lzsa/matchfinder.c
    ${UNREAL_ASM_COMPRESS_DIR}/lzsa/shrink_block_v1.c
    ${UNREAL_ASM_COMPRESS_DIR}/lzsa/shrink_block_v2.c
    ${UNREAL_ASM_COMPRESS_DIR}/lzsa/shrink_context.c
    ${UNREAL_ASM_COMPRESS_DIR}/lzsa/shrink_inmem.c
    ${UNREAL_ASM_COMPRESS_DIR}/lzsa/stream.c
    ${UNREAL_ASM_COMPRESS_DIR}/libdivsufsort/lib/divsufsort.c
    ${UNREAL_ASM_COMPRESS_DIR}/libdivsufsort/lib/divsufsort_utils.c
    ${UNREAL_ASM_COMPRESS_DIR}/libdivsufsort/lib/sssort.c
    ${UNREAL_ASM_COMPRESS_DIR}/libdivsufsort/lib/trsort.c
)
target_sources(unreal-asm PRIVATE ${UNREAL_ASM_COMPRESS_C_SOURCES})
# Vendored code is compiled with its warnings off (it is not ours to fix), only these files. No fused multiply-add:
# exomizer scores its paths in float, the same output on every platform.
if (MSVC)
    set(UNREAL_ASM_COMPRESS_C_FLAGS /W0)
else()
    set(UNREAL_ASM_COMPRESS_C_FLAGS -w -ffp-contract=off)
endif()
set_source_files_properties(${UNREAL_ASM_COMPRESS_C_SOURCES} PROPERTIES
    COMPILE_OPTIONS "${UNREAL_ASM_COMPRESS_C_FLAGS}"
    INCLUDE_DIRECTORIES "${UNREAL_ASM_COMPRESS_DIR}/libdivsufsort/include"
    # libdivsufsort's external names carry a prefix: zstd ships another libdivsufsort with the same ones
    COMPILE_DEFINITIONS "divsufsort_init=unrealasm_divsufsort_init;divsufsort_destroy=unrealasm_divsufsort_destroy;divsufsort_build_array=unrealasm_divsufsort_build_array;divbwt=unrealasm_divbwt;divsufsort_version=unrealasm_divsufsort_version;bw_transform=unrealasm_bw_transform;inverse_bw_transform=unrealasm_inverse_bw_transform;sufcheck=unrealasm_sufcheck;sa_search=unrealasm_sa_search;sa_simplesearch=unrealasm_sa_simplesearch;sssort=unrealasm_sssort;trsort=unrealasm_trsort")

# The tools read and write disk images through unreal-disk (the library itself does not depend on it): embedded it is
# the emulator's; standalone it is the sibling checkout
if (NOT TARGET unreal-disk)
    add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../unreal-disk ${CMAKE_CURRENT_BINARY_DIR}/unreal-disk)
endif()
add_library(unreal-asm-tools-common STATIC tools/common/diskfiles.cpp)
target_link_libraries(unreal-asm-tools-common PUBLIC unreal-asm unreal-disk)
target_compile_options(unreal-asm-tools-common PRIVATE ${UNREAL_ASM_WARNINGS})

# Command-line tool: zxasm (decision D-12)
add_executable(zxasm tools/zxasm/zxasm.cpp)
target_link_libraries(zxasm PRIVATE unreal-asm-tools-common)   # it brings unreal-asm and unreal-disk
target_compile_options(zxasm PRIVATE ${UNREAL_ASM_WARNINGS})

# Command-line tool: symconv, symbol files from any format to any format (symbols/tdd.md §10, S4)
add_executable(symconv tools/symconv/symconv.cpp)
target_link_libraries(symconv PRIVATE unreal-asm-tools-common)
target_compile_options(symconv PRIVATE ${UNREAL_ASM_WARNINGS})

# Examples (decision D-14): small programs on the public API, built with the library
foreach(example detect-encoding decode-encode read-hobeta convert-version convert-dialect)
    string(REPLACE "-" "" exampleTarget "unrealasmexample${example}")
    add_executable(${exampleTarget} examples/${example}/main.cpp)
    target_link_libraries(${exampleTarget} PRIVATE unreal-asm)
    target_compile_options(${exampleTarget} PRIVATE ${UNREAL_ASM_WARNINGS})
endforeach()

set(UNREAL_ASM_DIR ${CMAKE_CURRENT_SOURCE_DIR} CACHE INTERNAL "unreal-asm source directory")
set(UNREAL_ASM_WARNINGS_LIST "${UNREAL_ASM_WARNINGS}" CACHE INTERNAL "unreal-asm warning options")

# unreal-asm-tests needs the gtest target. Embedded in unreal-ng it is created later by core/tests (with that
# directory's flags), so the test target is defined at the end of the top-level directory; standalone this file adds
# GoogleTest itself.
function(unrealasm_add_tests)
    if (NOT TARGET gtest OR TARGET unreal-asm-tests)
        return()
    endif()
    add_executable(unreal-asm-tests
        ${UNREAL_ASM_DIR}/tests/main.cpp
        ${UNREAL_ASM_DIR}/tests/codepages_test.cpp
        ${UNREAL_ASM_DIR}/tests/detectors_test.cpp
        ${UNREAL_ASM_DIR}/tests/document_test.cpp
        ${UNREAL_ASM_DIR}/tests/registry_test.cpp
        ${UNREAL_ASM_DIR}/tests/textcodec_test.cpp
        ${UNREAL_ASM_DIR}/tests/sjasmpluscodec_test.cpp
        ${UNREAL_ASM_DIR}/tests/sjasmpluslower_test.cpp
        ${UNREAL_ASM_DIR}/tests/tasmcodec_test.cpp
        ${UNREAL_ASM_DIR}/tests/alasmcodec_test.cpp
        ${UNREAL_ASM_DIR}/tests/zxasmcodec_test.cpp
        ${UNREAL_ASM_DIR}/tests/stormcodec_test.cpp
        ${UNREAL_ASM_DIR}/tests/masmcodec_test.cpp
        ${UNREAL_ASM_DIR}/tests/genscodec_test.cpp
        ${UNREAL_ASM_DIR}/tests/zeuscodec_test.cpp
        ${UNREAL_ASM_DIR}/tests/xascodec_test.cpp
        ${UNREAL_ASM_DIR}/tests/stormfrontend_test.cpp
        ${UNREAL_ASM_DIR}/tests/zxasmfrontend_test.cpp
        ${UNREAL_ASM_DIR}/tests/xasfrontend_test.cpp
        ${UNREAL_ASM_DIR}/tests/alasmbackend_test.cpp
        ${UNREAL_ASM_DIR}/tests/xasbackend_test.cpp
        ${UNREAL_ASM_DIR}/tests/stormbackend_test.cpp
        ${UNREAL_ASM_DIR}/tests/tasmbackend_test.cpp
        ${UNREAL_ASM_DIR}/tests/zxasmbackend_test.cpp
        ${UNREAL_ASM_DIR}/tests/rasmbackend_test.cpp
        ${UNREAL_ASM_DIR}/tests/masmbackend_test.cpp
        ${UNREAL_ASM_DIR}/tests/gensbackend_test.cpp
        ${UNREAL_ASM_DIR}/tests/zeusbackend_test.cpp
        ${UNREAL_ASM_DIR}/tests/lasergeniusbackend_test.cpp
        ${UNREAL_ASM_DIR}/tests/prometheusbackend_test.cpp
        ${UNREAL_ASM_DIR}/tests/pasmbackend_test.cpp
        ${UNREAL_ASM_DIR}/tests/pasmobackend_test.cpp
        ${UNREAL_ASM_DIR}/tests/z88dkbackend_test.cpp
        ${UNREAL_ASM_DIR}/tests/trdos_test.cpp
        ${UNREAL_ASM_DIR}/tests/snapshot_test.cpp
        ${UNREAL_ASM_DIR}/tests/tape_test.cpp
        ${UNREAL_ASM_DIR}/tests/dialects_test.cpp
        ${UNREAL_ASM_DIR}/tests/tasmfrontend_test.cpp
        ${UNREAL_ASM_DIR}/tests/masmfrontend_test.cpp
        ${UNREAL_ASM_DIR}/tests/zeusfrontend_test.cpp
        ${UNREAL_ASM_DIR}/tests/gensfrontend_test.cpp
        ${UNREAL_ASM_DIR}/tests/asm80frontend_test.cpp
        ${UNREAL_ASM_DIR}/tests/prometheus_test.cpp
        ${UNREAL_ASM_DIR}/tests/z80n_test.cpp
        ${UNREAL_ASM_DIR}/tests/pasmofrontend_test.cpp
        ${UNREAL_ASM_DIR}/tests/z80asmfrontend_test.cpp
        ${UNREAL_ASM_DIR}/tests/zasmfrontend_test.cpp
        ${UNREAL_ASM_DIR}/tests/fantasmfrontend_test.cpp
        ${UNREAL_ASM_DIR}/tests/zmacrasmfrontend_test.cpp
        ${UNREAL_ASM_DIR}/tests/rasmdata_test.cpp
        ${UNREAL_ASM_DIR}/tests/rasminstructions_test.cpp
        ${UNREAL_ASM_DIR}/tests/rasmengine_test.cpp
        ${UNREAL_ASM_DIR}/tests/rasmfrontend_test.cpp
        ${UNREAL_ASM_DIR}/tests/odinspecasm_test.cpp
        ${UNREAL_ASM_DIR}/tests/lasergenius_test.cpp
        ${UNREAL_ASM_DIR}/tests/pasm_test.cpp
        ${UNREAL_ASM_DIR}/tests/symbols/symbol_test.cpp
        ${UNREAL_ASM_DIR}/tests/symbols/symbolindex_test.cpp
        ${UNREAL_ASM_DIR}/tests/symbols/symbolstore_test.cpp
        ${UNREAL_ASM_DIR}/tests/symbols/json_test.cpp
        ${UNREAL_ASM_DIR}/tests/symbols/bundles_test.cpp
        ${UNREAL_ASM_DIR}/tests/symbols/nativecodec_test.cpp
        ${UNREAL_ASM_DIR}/tests/symbols/labelfilecodecs_test.cpp
        ${UNREAL_ASM_DIR}/tests/symbols/tokenizer_test.cpp
        ${UNREAL_ASM_DIR}/tests/symbols/crossasmcodecs_test.cpp
        ${UNREAL_ASM_DIR}/tests/symbols/namerules_test.cpp
        ${UNREAL_ASM_DIR}/tests/symbols/scriptcodecs_test.cpp
        ${UNREAL_ASM_DIR}/tests/symbols/skoolkitcodecs_test.cpp
        ${UNREAL_ASM_DIR}/tests/symbols/fromsource_test.cpp
        ${UNREAL_ASM_DIR}/tests/symbols/live_test.cpp
        ${UNREAL_ASM_DIR}/tests/debuginfo/debuginfo_test.cpp
        ${UNREAL_ASM_DIR}/tests/sync_test.cpp
        ${UNREAL_ASM_DIR}/tests/diskfiles_test.cpp
        ${UNREAL_ASM_DIR}/tests/compress_test.cpp
        ${UNREAL_ASM_DIR}/tests/testpaths.cpp
    )
    # unreal-asm-tools-common brings unreal-asm after itself: named here too, it stood twice on the link line
    # ("ld: warning: ignoring duplicate libraries")
    target_link_libraries(unreal-asm-tests PRIVATE unreal-asm-tools-common gtest)
    target_include_directories(unreal-asm-tests PRIVATE ${UNREAL_ASM_DIR}/src ${UNREAL_ASM_DIR}/tests)
    # The repository's disk images (testdata/loaders/...) when embedded in unreal-ng; the tests needing them skip outside
    get_filename_component(UNREAL_ASM_REPO_TESTDATA ${UNREAL_ASM_DIR}/../../../../testdata ABSOLUTE)
    # Only testpaths.cpp sees the absolute paths: on the whole target they made every test object differ per checkout,
    # and a new worktree or clone compiled all of them again instead of taking them from the shared compiler cache
    set_source_files_properties(${UNREAL_ASM_DIR}/tests/testpaths.cpp PROPERTIES COMPILE_DEFINITIONS
        "UNREAL_ASM_TESTDATA_DIR=\"${UNREAL_ASM_DIR}/testdata\";UNREAL_ASM_REPO_TESTDATA_DIR=\"${UNREAL_ASM_REPO_TESTDATA}\"")
    target_compile_options(unreal-asm-tests PRIVATE ${UNREAL_ASM_WARNINGS_LIST})
    if (MINGW)
        # Runs without the MinGW runtime DLLs on the path, as core-tests does
        target_link_options(unreal-asm-tests PRIVATE -static)
    endif()
endfunction()

if (UNREAL_ASM_TESTS)
    if (CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
        if (NOT TARGET gtest)
            set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
            add_subdirectory(${UNREAL_ASM_GOOGLETEST_DIR} ${CMAKE_BINARY_DIR}/googletest EXCLUDE_FROM_ALL)
        endif()
        unrealasm_add_tests()
        enable_testing()
        add_test(NAME unreal-asm-tests COMMAND unreal-asm-tests)
    elseif (TARGET gtest)
        unrealasm_add_tests()
    else()
        cmake_language(DEFER DIRECTORY ${CMAKE_SOURCE_DIR} CALL unrealasm_add_tests)
    endif()
endif()

# unreal-asm-benchmarks (test-and-benchmark-plan.md §5, symbols/test-and-benchmark-plan.md §5): defined at the end of
# the top-level directory like the tests, so an emulator build with BENCHMARKS shares core/benchmarks' Google Benchmark
function(unrealasm_add_benchmarks)
    if (TARGET unreal-asm-benchmarks)
        return()
    endif()
    # Deferred (inside the emulator build) a subdirectory cannot be added any more ("Subdirectories may not be created
    # during deferred execution"): without a Google Benchmark target of the emulator's - the MinGW build compiles its
    # sources into core-benchmarks directly - there is nothing to link against, so the target is left out
    if (NOT TARGET benchmark AND NOT CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_FUNCTION_LIST_DIR)
        message(STATUS "unreal-asm-benchmarks: no Google Benchmark target in this build, not defined")
        return()
    endif()
    if (NOT TARGET benchmark)
        set(BENCHMARK_ENABLE_TESTING OFF CACHE BOOL "" FORCE)
        set(BENCHMARK_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
        add_subdirectory(${UNREAL_ASM_BENCHMARK_DIR} ${CMAKE_BINARY_DIR}/unreal-asm-googlebenchmark EXCLUDE_FROM_ALL)
    endif()
    add_executable(unreal-asm-benchmarks EXCLUDE_FROM_ALL
        ${UNREAL_ASM_DIR}/benchmarks/asm_benchmark.cpp
        ${UNREAL_ASM_DIR}/benchmarks/symbols_benchmark.cpp
    )
    target_link_libraries(unreal-asm-benchmarks PRIVATE unreal-asm benchmark::benchmark_main)
    target_include_directories(unreal-asm-benchmarks PRIVATE ${UNREAL_ASM_DIR}/src)
    target_compile_definitions(unreal-asm-benchmarks PRIVATE UNREAL_ASM_TESTDATA_DIR="${UNREAL_ASM_DIR}/testdata")
    target_compile_options(unreal-asm-benchmarks PRIVATE ${UNREAL_ASM_WARNINGS_LIST})
endfunction()

if (UNREAL_ASM_BENCHMARKS)
    if (CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
        unrealasm_add_benchmarks()
    else()
        cmake_language(DEFER DIRECTORY ${CMAKE_SOURCE_DIR} CALL unrealasm_add_benchmarks)
    endif()
endif()
