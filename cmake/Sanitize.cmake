# Sanitizer builds: -DSANITIZE=<list> instruments every target of the tree (compile and link).
#   address,undefined   AddressSanitizer + UndefinedBehaviorSanitizer (tools/sanitize/configure.sh asan)
#   thread              ThreadSanitizer (tools/sanitize/configure.sh tsan)
# A build directory of its own per kind: the instrumented objects never mix with a normal build.
# Guide: docs/testing/sanitizers.md
# Included by the root CMakeLists.txt and by unreal-qt/CMakeLists.txt (docker/linux/build.sh configures from there)
include_guard(GLOBAL)

set(SANITIZE "" CACHE STRING "Sanitizers to build with: address,undefined | thread | ... (empty: none)")

if (SANITIZE)
    if (MSVC)
        # MSVC has AddressSanitizer only
        if (NOT SANITIZE STREQUAL "address")
            message(FATAL_ERROR "SANITIZE=${SANITIZE}: MSVC supports SANITIZE=address only")
        endif ()
        # The instrumentation multiplies an object's sections: mcp-tools.cpp (since split into
        # mcp-tools-*.cpp) passed the COFF limit (C1128) without /bigobj
        add_compile_options(/fsanitize=address /bigobj)
    else ()
        add_compile_options(-fsanitize=${SANITIZE} -fno-omit-frame-pointer)
        add_link_options(-fsanitize=${SANITIZE})
        if (CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
            # gcc reports false maybe-uninitialized, array-bounds, stringop-overflow and stringop-overread inside
            # libstdc++ (<regex>, vector copies and initializer-list assignments, std::optional) once the sanitizers instrument it. The normal build keeps these warnings,
            # so a real one is still caught there; here they would only bury the sanitizer's own output
            add_compile_options(-Wno-maybe-uninitialized -Wno-array-bounds -Wno-stringop-overflow -Wno-stringop-overread)
            if (SANITIZE MATCHES "thread")
                # -Wtsan: TSan does not model atomic_thread_fence. Every fence of the tree orders atomics only (the
                # seqlocks of EmulationStats, AudioClock, TTDCursorCell and the profile ring: their fields are
                # std::atomic) or sits under a mutex TSan sees (Memory::UpdateFeatureCache): TSan cannot report a
                # race there, it only sees less order. A fence over plain fields would be a bug of its own
                add_compile_options(-Wno-tsan)
            endif ()
        endif ()
    endif ()
    message(STATUS "Sanitizers: ${SANITIZE}")
endif ()
