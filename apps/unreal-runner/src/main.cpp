// unreal-runner: a Qt-free one-shot runner of the core (docs/emulator/tools/unreal-runner.md)

#include <cstdio>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include "emulator/buildinfo.h"
#include "runner.h"
#include "runneroptions.h"

#if defined(_WIN32)
// clang-format off
#include <windows.h>
#include <shellapi.h>
// clang-format on
#include <io.h>

#include "common/stringhelper.h"
#define RUNNER_DUP _dup
#define RUNNER_DUP2 _dup2
#define RUNNER_FILENO _fileno
#define RUNNER_CLOSE _close
#define RUNNER_WRITE(fd, data, size) _write(fd, data, static_cast<unsigned>(size))
#else
#include <unistd.h>
#define RUNNER_DUP dup
#define RUNNER_DUP2 dup2
#define RUNNER_FILENO fileno
#define RUNNER_CLOSE close
#define RUNNER_WRITE(fd, data, size) write(fd, data, size)
#endif

namespace
{

/// stdout carries the summary (and a plan's report) only: from the run on, whatever the core prints there (its log
/// goes through printf and std::cout, also from the static destructors at exit) is sent to stderr, and the summary is
/// written to the real stdout through a saved descriptor
class StdoutToStderr
{
public:
    StdoutToStderr()
    {
        std::fflush(stdout);
        _saved = RUNNER_DUP(RUNNER_FILENO(stdout));
        if (_saved >= 0 && RUNNER_DUP2(RUNNER_FILENO(stderr), RUNNER_FILENO(stdout)) < 0)
        {
            RUNNER_CLOSE(_saved);
            _saved = -1;
        }
    }
    StdoutToStderr(const StdoutToStderr&) = delete;
    StdoutToStderr& operator=(const StdoutToStderr&) = delete;
    ~StdoutToStderr()
    {
        if (_saved >= 0)
            RUNNER_CLOSE(_saved);
    }

    /// To the real stdout (stdout itself when it could not be redirected)
    void WriteOut(const std::string& text)
    {
        std::cout.flush();
        std::fflush(stdout);
        if (_saved < 0)
        {
            std::cout << text << std::flush;
            return;
        }
        size_t done = 0;
        while (done < text.size())
        {
            const auto wrote = RUNNER_WRITE(_saved, text.data() + done, text.size() - done);
            if (wrote <= 0)
                break;
            done += static_cast<size_t>(wrote);
        }
    }

private:
    int _saved = -1;
};

}  // namespace

int main(int argc, char** argv)
{
    std::vector<std::string> args;
#if defined(_WIN32)
    // UTF-8 arguments (paths with non-ASCII names)
    (void)argc;
    (void)argv;
    int count = 0;
    if (LPWSTR* wide = CommandLineToArgvW(GetCommandLineW(), &count))
    {
        for (int i = 1; i < count; ++i)
            args.push_back(StringHelper::WideStringToString(wide[i]));
        LocalFree(wide);
    }
#else
    for (int i = 1; i < argc; ++i)
        args.emplace_back(argv[i]);
#endif

    runner::Options options;
    std::string error;
    if (!runner::Parse(args, options, error))
    {
        std::cerr << "unreal-runner: " << error << "\n";
        return runner::kExitUsage;
    }
    if (options.help)
    {
        std::cout << runner::Usage();
        return runner::kExitOk;
    }
    if (options.version)
    {
        std::cout << "unreal-runner " << buildinfo::kVersion << " (" << buildinfo::kGitBranch << "@"
                  << buildinfo::kGitCommit << ")\n";
        return runner::kExitOk;
    }
    std::ostringstream summary;
    StdoutToStderr redirect;
    const int code = runner::Run(options, summary, std::cerr);
    redirect.WriteOut(summary.str());
    return code;
}
