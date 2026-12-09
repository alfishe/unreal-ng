#pragma once

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <initializer_list>
#include <vector>

/// @brief The long tier of core-tests: `UNREAL_LONG_TESTS=1`.
///
/// A test proves its claim in the default run with the shortest scenario that can fail: a few frames, one replay, a
/// sample of a corpus (budget: about 10 ms, an integration test under 1 s). Where the full scenario finds more (every
/// file of a corpus, a whole boot, thousands of frames), it runs that too when the variable is set. CI's full run sets
/// it (`build-gcc-latest`). One variable for every suite: no new per-suite switch (core/tests/README.md, Test Speed).
namespace TestTier
{
/// @brief true when `UNREAL_LONG_TESTS` is `1`: run the full variants
inline bool Long()
{
    static const bool on = [] {
        const char* v = std::getenv("UNREAL_LONG_TESTS");
        return v && v[0] == '1' && v[1] == '\0';
    }();
    return on;
}

/// @brief true when `UNREAL_FUNCTIONAL_TESTS` is `1`: run the functional tests.
///
/// A functional test needs what a unit test must not touch: a real clock or timer, real threads whose pace decides the
/// outcome, the kernel (uhid), a boot scenario bounded by a deadline. Its suite name ends in `_Functional`, its file lives
/// in core/tests/functional/ (`*_functional_test.cpp`), and it skips itself (SKIP_UNLESS_FUNCTIONAL) unless this variable
/// is set: `UNREAL_FUNCTIONAL_TESTS=1 core-tests --gtest_filter='*_Functional.*'` runs exactly them. Not part of the
/// default run, nor of CI's (core/tests/README.md, Functional tests).
inline bool Functional()
{
    static const bool on = [] {
        const char* v = std::getenv("UNREAL_FUNCTIONAL_TESTS");
        return v && v[0] == '1' && v[1] == '\0';
    }();
    return on;
}

/// @brief true in a ThreadSanitizer build (tools/sanitize/configure.sh tsan). Only for code TSan cannot run: a
/// library whose own threads it never saw start (NVIDIA's libnvcuvid signals a condition variable through glibc's old
/// symbol from such a thread, and TSan's allocator crashes on its missing thread state)
constexpr bool ThreadSanitizer()
{
#if defined(__SANITIZE_THREAD__)
    return true;
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer)
    return true;
#else
    return false;
#endif
#else
    return false;
#endif
}

/// @brief true in an AddressSanitizer or ThreadSanitizer build (tools/sanitize/configure.sh). Only for what a
/// sanitizer makes meaningless, not for code that fails under it: a ratio of two wall-clock timings (the instrumentation
/// slows memory work several times over, and not evenly), the resident size of the process (shadow memory,
/// quarantine), the length of a single-threaded fuzz run under TSan
constexpr bool Sanitizer()
{
#if defined(__SANITIZE_THREAD__) || defined(__SANITIZE_ADDRESS__)
    return true;
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer) || __has_feature(address_sanitizer)
    return true;
#else
    return false;
#endif
#else
    return false;
#endif
}

/// @brief `full` in the long tier, `quick` otherwise
template <typename T>
T Pick(T quick, T full)
{
    return Long() ? full : quick;
}

/// @brief A corpus: every file in the long tier, otherwise those of @p files named in @p sample (a file name each)
inline std::vector<std::filesystem::path> Sample(const std::vector<std::filesystem::path>& files,
                                                 std::initializer_list<const char*> sample)
{
    if (Long())
        return files;
    std::vector<std::filesystem::path> picked;
    for (const std::filesystem::path& file : files)
        if (std::any_of(sample.begin(), sample.end(), [&](const char* name) { return file.filename() == name; }))
            picked.push_back(file);
    return picked;
}
}  // namespace TestTier

/// @brief First line of a boot-bound test: skips unless `UNREAL_LONG_TESTS=1`.
///
/// A test that boots an operating system or a firmware (a BIOS POST, DSS, CP/M, NedoOS, NextZXOS, TR-DOS from a disk,
/// the GS firmware) runs seconds of emulated time: it can not fit the default run's budget, so it runs in the long tier
/// only (core/tests/README.md, The budget). A test that needs a booted machine for something else starts from a snapshot
/// or a short prepared state instead.
#define SKIP_UNLESS_LONG()                                                                                   \
    do                                                                                                        \
    {                                                                                                         \
        if (!TestTier::Long())                                                                                \
            GTEST_SKIP() << "boot-bound: set UNREAL_LONG_TESTS=1";                                            \
    } while (0)

/// @brief First line of a functional test (and of its fixture's SetUp): skips unless `UNREAL_FUNCTIONAL_TESTS=1`
#define SKIP_UNLESS_FUNCTIONAL()                                                                              \
    do                                                                                                        \
    {                                                                                                         \
        if (!TestTier::Functional())                                                                          \
            GTEST_SKIP() << "functional test: set UNREAL_FUNCTIONAL_TESTS=1 and filter '*_Functional.*'";    \
    } while (0)
