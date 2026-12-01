// Subprocess (core/recording/src/common/subprocess.h): the program it starts (ffmpeg for a recording) gets the three
// pipes and nothing else of the emulator's. An inherited descriptor outlives the emulator in a child left behind: the
// CLI / GDB / DeZog / ZRCP listening sockets once stayed taken by such an ffmpeg, their ports never accepting again

#include <gtest/gtest.h>

#ifndef _WIN32

#include <cerrno>
#include <fcntl.h>
#include <unistd.h>

#include "_helpers/testwaithelper.h"
#include "common/subprocess.h"

namespace
{
/// The read end has seen its writer gone (EOF), not just no data yet
bool AtEof(int readFd)
{
    char byte = 0;
    const ssize_t n = read(readFd, &byte, 1);
    return n == 0;
}
} // namespace

TEST(Subprocess_Test, TheChildKeepsNoDescriptorOfTheParent)
{
    // An inheritable pipe of the parent's (no close-on-exec), as the servers' sockets were
    int pipeFds[2] = {-1, -1};
    ASSERT_EQ(pipe(pipeFds), 0);
    fcntl(pipeFds[0], F_SETFL, fcntl(pipeFds[0], F_GETFL) | O_NONBLOCK);

    // A child that stays until its stdin closes
    Subprocess child;
    ASSERT_TRUE(child.spawn("/bin/sh", {"-c", "cat > /dev/null"})) << child.getLastError();

    // Ours closed: the read end sees EOF only when no child holds the write end
    close(pipeFds[1]);
    const bool eof = TestWait::For([&]() { return AtEof(pipeFds[0]); });
    EXPECT_TRUE(eof) << "the child kept the parent's pipe open";

    child.closeStdin();
    EXPECT_EQ(child.waitForFinished(5000), 0);
    close(pipeFds[0]);
}

#endif
