#pragma once

#include <string>

// Platform-specific socket implementation
#ifdef _WIN32
// Windows socket headers
// CRITICAL: winsock2.h MUST be included BEFORE windows.h to avoid conflicts
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX  // Prevent min/max macros from windows.h
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <io.h>


#ifdef _MSC_VER  // MSVC only: gcc (MinGW) warns on the pragma, the libraries are on its link line
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "iphlpapi.lib")
#endif

// Platform-specific defines
#define SOCKET_CLOSE_GRACEFUL 1
#define SOCKET_ERROR_AGAIN WSAEWOULDBLOCK

// send / recv / select lengths: int on Winsock, size_t on POSIX (a cast to it is explicit on Windows, a no-op on POSIX)
using SocketLength = int;

#ifndef _WIN32
// Platform-specific defines for non-Windows
#define SOCKET_ERROR_AGAIN EAGAIN
#endif

// Ensure FIONBIO is defined
#ifndef FIONBIO
#define FIONBIO 0x8004667E  // Standard FIONBIO value for Windows
#endif

// Define UNIX-like constants and types for Windows
#define SOCK_NONBLOCK 0
#define SOL_TCP IPPROTO_TCP

// Windows doesn't have socklen_t, it uses int instead
#ifndef socklen_t
typedef int socklen_t;
#endif

// Windows doesn't have ssize_t
#ifndef ssize_t
#ifdef _WIN64
typedef __int64 ssize_t;
#else
typedef long ssize_t;
#endif
#endif

// Map POSIX error codes to Windows socket error codes
#ifndef EWOULDBLOCK
#define EWOULDBLOCK WSAEWOULDBLOCK
#endif
#ifndef EAGAIN
#define EAGAIN WSAEWOULDBLOCK
#endif
#ifndef EINTR
#define EINTR WSAEINTR
#endif
#ifndef EBADF
#define EBADF WSAEBADF
#endif

// Windows uses WSAGetLastError() instead of errno for socket operations
// We'll define a macro for convenience (used alongside getLastSocketError())
#ifndef errno
#define errno WSAGetLastError()
#endif

namespace win_sockets
{
// Windows doesn't have these functions, so we need to define them
inline int close(SOCKET s)
{
    return closesocket(s);
}

// Initialize Windows sockets
inline bool initializeSockets()
{
    WSADATA wsaData;
    return WSAStartup(MAKEWORD(2, 2), &wsaData) == 0;
}

// Cleanup Windows sockets
inline void cleanupSockets()
{
    WSACleanup();
}

// Wake whoever waits on the socket (recv answers 0) without closing it: its owner closes it (Windows implementation)
inline void shutdownSocket(SOCKET sock)
{
    if (sock != INVALID_SOCKET)
        shutdown(sock, SD_BOTH);
}

// Close socket safely (Windows implementation)
inline void closeSocket(SOCKET& sock)
{
    if (sock != INVALID_SOCKET)
    {
        shutdown(sock, SD_BOTH);
        closesocket(sock);
        sock = INVALID_SOCKET;
    }
}

// Windows-specific socket error handling
inline int getLastSocketError()
{
    return WSAGetLastError();
}

// Set socket to non-blocking mode (Windows implementation)
inline bool setSocketNonBlocking(SOCKET sock)
{
    if (sock == INVALID_SOCKET)
    {
        return false;
    }
    u_long mode = 1;  // 1 to enable non-blocking mode
    return ioctlsocket(sock, FIONBIO, &mode) == 0;
}
}  // namespace win_sockets
#else
// UNIX socket headers
#include <arpa/inet.h>
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

// UNIX socket type
typedef int SOCKET;
using SocketLength = size_t;  // see the Windows branch
#define INVALID_SOCKET (-1)
#define SOCKET_ERROR (-1)

namespace unix_sockets
{
// Initialize and cleanup are no-ops on UNIX
inline bool initializeSockets()
{
    // Debug-server writes (send/sendAll/sendLine) must not kill the process
    // when a client drops mid-response: writing to a socket whose peer has
    // closed raises SIGPIPE. Ignore it process-wide and let the write fail
    // with EPIPE instead - same policy as the MCP bridge and named_pipe.
    // (Windows has no SIGPIPE; Winsock reports WSAECONNRESET via the write.)
    std::signal(SIGPIPE, SIG_IGN);
    return true;
}

inline void cleanupSockets()
{
    // No cleanup needed for UNIX
}

// Wake whoever waits on the socket (recv answers 0) without closing it: its owner closes it (UNIX implementation)
inline void shutdownSocket(SOCKET sock)
{
    if (sock != INVALID_SOCKET)
        shutdown(sock, SHUT_RDWR);
}

// Close socket safely (UNIX implementation)
inline void closeSocket(SOCKET& sock)
{
    if (sock != INVALID_SOCKET)
    {
        shutdown(sock, SHUT_RDWR);
        close(sock);
        sock = INVALID_SOCKET;
    }
}

// UNIX-specific socket error handling
inline int getLastSocketError()
{
    return errno;
}

// Set socket to non-blocking mode (UNIX implementation)
inline bool setSocketNonBlocking(SOCKET sock)
{
    int flags = fcntl(sock, F_GETFL, 0);
    if (flags == -1)
        return false;
    return fcntl(sock, F_SETFL, flags | O_NONBLOCK) != -1;
}
}  // namespace unix_sockets
#endif

// Platform-agnostic interface

// Wake whoever waits on the socket without closing it (platform-agnostic)
inline void shutdownSocket(SOCKET sock)
{
#ifdef _WIN32
    win_sockets::shutdownSocket(sock);
#else
    unix_sockets::shutdownSocket(sock);
#endif
}

// Close socket safely (platform-agnostic)
inline void closeSocket(SOCKET& sock)
{
#ifdef _WIN32
    win_sockets::closeSocket(sock);
#else
    unix_sockets::closeSocket(sock);
#endif
}

#ifdef _WIN32
// Use Windows implementations
inline int close(SOCKET s)
{
    return win_sockets::close(s);
}

inline bool initializeSockets()
{
    return win_sockets::initializeSockets();
}

inline void cleanupSockets()
{
    win_sockets::cleanupSockets();
}

inline int getLastSocketError()
{
    return win_sockets::getLastSocketError();
}

inline bool setSocketNonBlocking(SOCKET sock)
{
    return win_sockets::setSocketNonBlocking(sock);
}
#else
// Use UNIX implementations
inline bool initializeSockets()
{
    return unix_sockets::initializeSockets();
}

inline void cleanupSockets()
{
    unix_sockets::cleanupSockets();
}

inline int getLastSocketError()
{
    return unix_sockets::getLastSocketError();
}

inline bool setSocketNonBlocking(SOCKET sock)
{
    return unix_sockets::setSocketNonBlocking(sock);
}
#endif

// Reject a bind onto a port another live socket already owns, matching POSIX
// semantics for a server socket that must fail loudly on a busy port.
//
// SO_REUSEADDR means different things on the two platform families: on POSIX
// it only lets a new socket reuse an address still lingering in TIME_WAIT
// from a previous listener - a second bind() while the first socket is
// actually LISTENing still fails with EADDRINUSE, which is what
// "StartFailsWhenPortBusy"-style tests rely on. On Windows, SO_REUSEADDR
// additionally allows two live sockets to bind and listen on the exact same
// port simultaneously (a long-standing Winsock quirk, not a bug) - a second
// server on a "busy" port silently succeeds instead of failing. Windows adds
// SO_EXCLUSIVEADDRUSE specifically to opt back into the POSIX-like exclusive
// behavior, so use that there instead of SO_REUSEADDR.
inline void setListenSocketReuseAddr(SOCKET sock)
{
    int opt = 1;
#ifdef _WIN32
    setsockopt(sock, SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
               reinterpret_cast<const char*>(&opt), sizeof(opt));
#else
    setsockopt(sock, SOL_SOCKET, SO_REUSEADDR,
               reinterpret_cast<const char*>(&opt), sizeof(opt));
#endif
}

// Keep the socket out of every process the emulator starts (ffmpeg for a recording, a companion daemon). Inherited,
// a listening socket outlives the emulator in the child: the port stays taken and its connections are never accepted.
// Call it on every listening and accepted socket
inline void setSocketNoInherit(SOCKET sock)
{
    if (sock == INVALID_SOCKET)
        return;
#ifdef _WIN32
    SetHandleInformation(reinterpret_cast<HANDLE>(sock), HANDLE_FLAG_INHERIT, 0);
#else
    const int flags = fcntl(sock, F_GETFD, 0);
    if (flags != -1)
        fcntl(sock, F_SETFD, flags | FD_CLOEXEC);
#endif
}

// Wait for socket to become readable (cross-platform, no FD_SETSIZE limit)
// Returns: 1 if readable, 0 if timeout, -1 on error
inline int waitForSocketRead(SOCKET sock, int timeoutMs)
{
#ifdef _WIN32
    WSAPOLLFD pfd;
    pfd.fd = sock;
    pfd.events = POLLIN;
    pfd.revents = 0;
    return WSAPoll(&pfd, 1, timeoutMs);
#else
    struct pollfd pfd;
    pfd.fd = sock;
    pfd.events = POLLIN;
    pfd.revents = 0;
    return poll(&pfd, 1, timeoutMs);
#endif
}

// Where a connected socket's client is: "192.168.1.5:51234" ("[::1]:51234" for IPv6), empty when unknown. The GUI
// shows it to the user while the client holds the emulator's run control (execution arbiter design §6a)
inline std::string PeerAddressOf(SOCKET sock)
{
    sockaddr_storage address{};
    socklen_t length = sizeof(address);
    if (getpeername(sock, reinterpret_cast<sockaddr*>(&address), &length) != 0)
        return {};
    char host[INET6_ADDRSTRLEN] = {};
    if (address.ss_family == AF_INET)
    {
        const auto* v4 = reinterpret_cast<const sockaddr_in*>(&address);
        inet_ntop(AF_INET, &v4->sin_addr, host, sizeof(host));
        return std::string(host) + ":" + std::to_string(ntohs(v4->sin_port));
    }
    if (address.ss_family == AF_INET6)
    {
        const auto* v6 = reinterpret_cast<const sockaddr_in6*>(&address);
        inet_ntop(AF_INET6, &v6->sin6_addr, host, sizeof(host));
        return "[" + std::string(host) + "]:" + std::to_string(ntohs(v6->sin6_port));
    }
    return "local socket";
}
