#pragma once

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

/// @brief Cross-platform pipe to a child process, the writer's end
///
/// On Unix: an anonymous pipe. The reader's end goes to the child as an inherited descriptor (readerDescriptor: the
/// spawner keeps it open in the child, ffmpeg reads readerPath() = "pipe:N"); the parent releases its copy once the
/// child runs (releaseReader). Its life is the processes': the emulator gone (killed too), the reader sees the end;
/// the reader gone, a write fails. A FIFO opened by name could leave an ffmpeg blocked in open() for good when the
/// emulator died before its writer came (it kept its inherited descriptors and its directory with it).
/// On Windows: the pipe \\.\pipe\<name> made with CreateNamedPipe(): one instance (a second pipe of the same name is
/// refused, so nobody can take the name first), local clients only, open to this user alone; when the reader's
/// process is known (setReaderProcess) a client of another process is refused.
///
/// Used by FFmpegPipeEncoder and the window recorder to feed several input streams (video, sound) to one ffmpeg.
///
/// Two ways to write:
/// - blocking (openForWriteTimeout, write): the pipe's backpressure throttles the writer; both waits end on a
///   timeout or the abort flag, never hang on a reader that is gone or never came
/// - non-blocking (tryOpenForWrite, tryWrite, flushed): nothing waits; for a writer that feeds two pipes of one
///   reader from one thread (a writer stuck on one pipe while the reader waits for the other would be a deadlock)
class NamedPipe
{
public:
    NamedPipe() = default;
    ~NamedPipe();

    // Non-copyable, non-movable (owns OS handle)
    NamedPipe(const NamedPipe&) = delete;
    NamedPipe& operator=(const NamedPipe&) = delete;
    NamedPipe(NamedPipe&&) = delete;
    NamedPipe& operator=(NamedPipe&&) = delete;

    /// @brief A name no other pipe has, in this process or another: `tag`, the process id, a counter and 64 random
    /// bits. The Windows pipe's name, or a FIFO's file name (in a private directory)
    static std::string uniqueName(const std::string& tag);

    /// @brief What the reader opens (ffmpeg's input): \\.\pipe\<name> on Windows, "pipe:N" on Unix (N: the
    /// inherited descriptor); empty before create()
    std::string readerPath() const;

    /// @brief Make the pipe, before the reader starts. Unix: an anonymous pipe, `path` only names it in messages;
    /// Windows: the pipe named `path` (a name in use is refused)
    bool create(const std::string& path);

    /// @brief Unix: the reader's end, close-on-exec; the spawner keeps it open in the child it starts
    /// (Subprocess::spawn's keepDescriptors, a QProcess child modifier). -1: none (Windows, or released)
    int readerDescriptor() const;

    /// @brief Unix: close the parent's copy of the reader's end once the child holds it (from then on the child
    /// gone is a failed write, not a wait). Released before any child took it, the first write fails
    void releaseReader();

    /// @brief Only this process may open the pipe (Windows; the FIFO is guarded by its directory). Before the
    /// reader connects: a client of another process is refused and the pipe fails
    void setReaderProcess(uint64_t processId) { _readerProcess = processId; }

    /// @brief Wait for the reader to open the pipe (blocking mode; Unix: open from create() on)
    /// @param timeoutMs Timeout in milliseconds
    /// @param abortFlag Aborts the wait when it becomes true
    /// @return true if the reader is there
    bool openForWriteTimeout(int timeoutMs, const std::atomic<bool>* abortFlag = nullptr);

    /// @brief Write all of `data` (blocks while the pipe is full; returns when the reader has room for all of it)
    /// @return true if all bytes were written; false: the reader is gone, or aborted
    bool write(const void* data, size_t size, const std::atomic<bool>* abortFlag = nullptr);

    /// @brief Non-blocking: true once the reader has opened the pipe (Unix: from create() on). False: not yet, or
    /// failed (failed() tells)
    bool tryOpenForWrite();

    /// @brief Non-blocking: hand over what the pipe takes now
    /// @return the bytes taken (0: the pipe is full, try again), -1: the reader is gone (failed())
    int64_t tryWrite(const void* data, size_t size);

    /// @brief Non-blocking: everything handed over is in the pipe (Windows: no write in flight). Close only then,
    /// or the last bytes are dropped
    bool flushed();

    /// @brief Close the writer's end: the reader reads what is in the pipe, then the end. A write still in flight
    /// is cancelled
    void close();

    /// @brief Remove what the pipe left in the filesystem (nothing on either: a no-op kept for the callers)
    static void remove(const std::string& path);

    /// @brief The writer's end is open (the reader has opened the pipe)
    bool isOpen() const;

    /// @brief The pipe failed: see getLastError()
    bool failed() const { return _failed; }

    /// @brief Get the pipe's name or path as given to create()
    const std::string& getPath() const { return _path; }

    /// @brief Get last error message
    std::string getLastError() const { return _lastError; }

private:
    bool fail(const std::string& why);

    std::string _path;
    std::string _lastError;
    bool _failed = false;
    uint64_t _readerProcess = 0;
#ifdef _WIN32
    bool connectDone();
    int pollWrite();
    void cancelWrite();

    void* _handle = nullptr;        ///< HANDLE of the pipe
    void* _connectEvent = nullptr;  ///< HANDLE: the overlapped connect's
    void* _writeEvent = nullptr;    ///< HANDLE: the overlapped writes'
    std::vector<unsigned char> _connectOverlapped;  ///< OVERLAPPED (kept opaque: no windows.h here)
    std::vector<unsigned char> _writeOverlapped;
    std::vector<uint8_t> _pending;  ///< the bytes of the non-blocking write in flight (the system reads them)
    bool _connecting = false;       ///< the overlapped connect is pending
    bool _connected = false;
    bool _writing = false;          ///< a write is in flight
#else
    int _fd = -1;        ///< the writer's end (non-blocking, close-on-exec)
    int _readerFd = -1;  ///< the reader's end until releaseReader (close-on-exec)
#endif
};
