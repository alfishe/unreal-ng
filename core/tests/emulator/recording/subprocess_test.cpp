// Subprocess (core/recording/src/common/subprocess.h): the program it starts (ffmpeg for a recording) gets the three
// pipes and nothing else of the emulator's. An inherited descriptor outlives the emulator in a child left behind: the
// CLI / GDB / DeZog / ZRCP listening sockets once stayed taken by such an ffmpeg, their ports never accepting again

#include <gtest/gtest.h>

#ifndef _WIN32

#include <cerrno>
#include <fcntl.h>
#include <unistd.h>

#include <string>

#include "_helpers/testwaithelper.h"
#include "common/named_pipe.h"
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

/// A pipe's reader end kept for the child (as ffmpeg reads "pipe:N"): the bytes arrive, and the writer gone (closed
/// here; an emulator killed closes it the same way) the child sees the end and exits. A FIFO opened by name left an
/// ffmpeg blocked in open() for good when the emulator died before its writer came
TEST(Subprocess_Test, TheChildReadsAKeptPipeEndAndSeesTheWriterGo)
{
    NamedPipe pipe;
    ASSERT_TRUE(pipe.create(NamedPipe::uniqueName("kept"))) << pipe.getLastError();
    const int readerEnd = pipe.readerDescriptor();
    ASSERT_GE(readerEnd, 0);

    Subprocess child;
    ASSERT_TRUE(child.spawn("/bin/sh", {"-c", "cat <&" + std::to_string(readerEnd)}, {readerEnd}))
        << child.getLastError();
    pipe.releaseReader();  // the child holds it now

    ASSERT_TRUE(pipe.write("hello", 5)) << pipe.getLastError();
    pipe.close();
    child.closeStdin();
    EXPECT_EQ(child.readAllStdout(), "hello");
    EXPECT_EQ(child.waitForFinished(5000), 0) << "the writer gone, the child saw the end";
}

#endif
