# libFuzzer targets of the core's loaders: unreal-core-fuzz-<target>, one per target of fuzzone.h, on the core library
# the tree builds with -DSANITIZE=address,undefined,fuzzer-no-link (the coverage libFuzzer follows, ASan, UBSan).
# README.md here
if (NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    message(FATAL_ERROR "UNREAL_FUZZ needs clang (libFuzzer): -DCMAKE_CXX_COMPILER=clang++")
endif ()
if (NOT SANITIZE MATCHES "fuzzer-no-link")
    message(FATAL_ERROR "UNREAL_FUZZ needs the tree instrumented for libFuzzer: -DSANITIZE=address,undefined,fuzzer-no-link")
endif ()

file(STRINGS fuzzone.h UNREAL_CORE_FUZZ_LINE REGEX "^    X\\(")
string(REGEX MATCHALL "X\\(([a-z0-9]+)\\)" UNREAL_CORE_FUZZ_ITEMS "${UNREAL_CORE_FUZZ_LINE}")
foreach (item ${UNREAL_CORE_FUZZ_ITEMS})
    string(REGEX REPLACE "X\\(([a-z0-9]+)\\)" "\\1" target "${item}")
    add_executable(unreal-core-fuzz-${target} fuzzer.cpp fuzzone.cpp fdcfuzz.cpp)
    # _CODE_UNDER_TEST: the controller targets drive WD1793 / uPD765 through their CUT wrappers, as core-tests does
    target_compile_definitions(unreal-core-fuzz-${target} PRIVATE UNREAL_CORE_FUZZ_TARGET=${target} _CODE_UNDER_TEST)
    target_link_libraries(unreal-core-fuzz-${target} PRIVATE core)
    target_link_options(unreal-core-fuzz-${target} PRIVATE -fsanitize=fuzzer)
    add_dependencies(unreal-core-fuzz-${target} runtime-data)  # the machine targets' ROMs and configs, as core-tests
endforeach ()
