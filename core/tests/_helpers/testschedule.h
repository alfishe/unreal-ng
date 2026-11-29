#pragma once

#include "gtest/gtest.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

/// Shards by the time each test took last time, not by count.
///
/// GoogleTest's own sharding deals the tests out round-robin, so a shard's run time is luck: on 88 shards (Linux
/// build host, 12.5k tests, 2026-11-28) the shards took 7 to 32 s for an even share of 18 s, and the run lasts as long
/// as its slowest shard. With UNREAL_TEST_TIMES set (scripts/run-tests-parallel.*), each shard process reads the
/// times of the previous run from <dir>/current/*.txt, deals all tests longest first to the least loaded shard (the
/// same deal in every process: same binary, same files) and runs its share through the filter flag instead of
/// GTEST_SHARD_INDEX. It writes this run's times to <dir>/next/shard-<index>.txt; the runner script makes them
/// current once every shard has written its file, so a run never reads a file another shard is writing.
///
/// Off (GoogleTest's sharding) when there are no times yet, with an explicit --gtest_filter, or for a name the filter
/// syntax cannot carry. A test with no time (new) counts as kUnknownSeconds.
class TestSchedule : public ::testing::EmptyTestEventListener
{
public:
    /// Call after InitGoogleTest, before RUN_ALL_TESTS. Returns the listener that records this run's times (owned by
    /// GoogleTest once appended), or nullptr when the run is not a scheduled shard
    static TestSchedule* Install()
    {
        const char* dir = std::getenv("UNREAL_TEST_TIMES");
        const char* total = std::getenv("GTEST_TOTAL_SHARDS");
        const char* index = std::getenv("GTEST_SHARD_INDEX");
        if (!dir || !*dir || !total || !index)
            return nullptr;
        // A death test's child re-runs one test by name; an explicit filter is the caller's choice
        if (!GTEST_FLAG_GET(internal_run_death_test).empty() || GTEST_FLAG_GET(filter) != "*")
            return nullptr;

        const int shards = std::atoi(total);
        const int shard = std::atoi(index);
        if (shards < 1 || shard < 0 || shard >= shards)
            return nullptr;

        auto* schedule = new TestSchedule(dir, shard);
        const std::unordered_map<std::string, double> times = ReadTimes(schedule->_dir / "current");
        if (!times.empty())
        {
            std::string filter;
            if (Deal(times, shards, shard, filter))
            {
                GTEST_FLAG_SET(filter, filter);
                // GoogleTest 1.18 reads the shard variables into flags at start-up; death test children read the
                // variables again
                GTEST_FLAG_SET(total_shards, -1);
                GTEST_FLAG_SET(shard_index, -1);
                UnsetEnv("GTEST_TOTAL_SHARDS");
                UnsetEnv("GTEST_SHARD_INDEX");
            }
        }
        return schedule;
    }

private:
    static constexpr double kUnknownSeconds = 0.05;

    std::filesystem::path _dir;
    int _shard = 0;
    std::vector<std::pair<std::string, double>> _ran;

    TestSchedule(const char* dir, int shard) : _dir(dir), _shard(shard) {}

    void OnTestEnd(const ::testing::TestInfo& test) override
    {
        const double seconds = static_cast<double>(test.result()->elapsed_time()) / 1000.0;
        _ran.emplace_back(std::string(test.test_suite_name()) + "." + test.name(), seconds);
    }

    void OnTestProgramEnd(const ::testing::UnitTest&) override
    {
        std::error_code ec;
        const std::filesystem::path next = _dir / "next";
        std::filesystem::create_directories(next, ec);
        const std::filesystem::path file = next / ("shard-" + std::to_string(_shard) + ".txt");
        const std::filesystem::path temp = next / ("shard-" + std::to_string(_shard) + ".tmp");
        {
            std::ofstream out(temp, std::ios::trunc);
            if (!out)
                return;
            for (const auto& [name, seconds] : _ran)
                out << name << '\t' << seconds << '\n';
        }
        std::filesystem::rename(temp, file, ec);
    }

    static std::unordered_map<std::string, double> ReadTimes(const std::filesystem::path& dir)
    {
        std::unordered_map<std::string, double> times;
        std::error_code ec;
        for (const auto& entry : std::filesystem::directory_iterator(dir, ec))
        {
            if (entry.path().extension() != ".txt")
                continue;
            std::ifstream in(entry.path());
            std::string line;
            while (std::getline(in, line))
            {
                const size_t tab = line.find('\t');
                if (tab == std::string::npos || tab == 0)
                    continue;
                times[line.substr(0, tab)] = std::atof(line.c_str() + tab + 1);
            }
        }
        return times;
    }

    /// Longest first, each to the shard with the least time so far (ties: lower index). False when a name of this
    /// shard holds a character the filter syntax reads as a pattern
    static bool Deal(const std::unordered_map<std::string, double>& times, int shards, int shard, std::string& filter)
    {
        const bool alsoDisabled = GTEST_FLAG_GET(also_run_disabled_tests);
        std::vector<std::pair<double, std::string>> tests;
        const ::testing::UnitTest& unit = *::testing::UnitTest::GetInstance();
        for (int s = 0; s < unit.total_test_suite_count(); ++s)
        {
            const ::testing::TestSuite& suite = *unit.GetTestSuite(s);
            const std::string suiteName = suite.name();
            for (int t = 0; t < suite.total_test_count(); ++t)
            {
                const ::testing::TestInfo& info = *suite.GetTestInfo(t);
                const std::string testName = info.name();
                if (!alsoDisabled && (suiteName.rfind("DISABLED_", 0) == 0 || testName.rfind("DISABLED_", 0) == 0))
                    continue;
                std::string name = suiteName + "." + testName;
                const auto it = times.find(name);
                tests.emplace_back(it != times.end() ? it->second : kUnknownSeconds, std::move(name));
            }
        }
        std::sort(tests.begin(), tests.end(), [](const auto& a, const auto& b) {
            return a.first != b.first ? a.first > b.first : a.second < b.second;
        });

        std::vector<double> load(static_cast<size_t>(shards), 0.0);
        for (const auto& [seconds, name] : tests)
        {
            const size_t least = static_cast<size_t>(std::min_element(load.begin(), load.end()) - load.begin());
            load[least] += seconds;
            if (static_cast<int>(least) != shard)
                continue;
            if (name.find_first_of(":*?-") != std::string::npos)
                return false;
            if (!filter.empty())
                filter += ':';
            filter += name;
        }
        // A shard with nothing to run (more shards than tests) still must not fall back to running everything
        if (filter.empty())
            filter = "-*";
        return true;
    }

    static void UnsetEnv(const char* name)
    {
#ifdef _WIN32
        _putenv_s(name, "");
#else
        unsetenv(name);
#endif
    }
};
