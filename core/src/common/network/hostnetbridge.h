#pragma once

/// @file hostnetbridge.h
/// @brief IHostNet over real host sockets (network adapters TDD §3).
///
/// One worker thread owns every host socket: commands from the emulation
/// thread go into a queue, the worker polls its sockets and turns what happens
/// into HostNetEvents. A second worker resolves names (getaddrinfo blocks). The
/// emulation thread never waits for the host.
///
/// Mutex-guarded queues. A command wakes the worker at once through a loopback
/// datagram to itself (before, every guest send waited for the end of a 10 ms
/// poll). With no socket open the worker sleeps until a command comes (it looks
/// on its own once a second at most); with sockets the poll keeps a 10 ms bound
/// for the connect deadlines and the guest's backpressure.

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "common/network/hostnet.h"
#include "common/network/hosttls.h"
#include "common/network/netsockets.h"

class HostNetBridge : public IHostNet
{
public:
    struct Options
    {
        uint32_t connectTimeoutMs = 10000;       ///< a TCP connect gives up after this (the W5300 would take 31.8 s)
        uint32_t maxQueuedSendBytes = 1u << 20;  ///< per TCP socket; more is dropped with a Reset
        uint32_t maxQueuedEvents = 4096;         ///< events not yet taken; more closes the socket with a Reset
    };

    HostNetBridge();
    explicit HostNetBridge(const Options& options);
    ~HostNetBridge() override;

    HostNetBridge(const HostNetBridge&) = delete;
    HostNetBridge& operator=(const HostNetBridge&) = delete;

    // IHostNet
    void TcpConnect(uint16_t socket, const NetEndpoint& to) override;
    void TcpConnectTls(uint16_t socket, const NetEndpoint& to, const std::string& serverName) override;
    void TcpSend(uint16_t socket, const uint8_t* data, uint32_t length) override;
    void TcpShutdownWrite(uint16_t socket) override;
    void TcpListen(uint16_t socket, const NetEndpoint& local) override;
    void UdpSend(uint16_t socket, const NetEndpoint& to, const uint8_t* data, uint32_t length) override;
    void DnsQuery(uint16_t socket, const NetEndpoint& server, const uint8_t* query, uint32_t length) override;
    void IcmpEcho(uint16_t socket, const NetEndpoint& to, const uint8_t* data, uint32_t length) override;
    void SerialOpen(uint16_t socket, const std::string& device, uint32_t baud) override;
    void SerialConfigure(uint16_t socket, const SerialLine& line) override;
    void SerialModemLines(uint16_t socket, bool rts, bool dtr) override;
    void Close(uint16_t socket) override;
    void CloseAll() override;
    bool PollEvent(HostNetEvent& out) override;

    /// Name lookup used for DNS answers; tests replace it (no host resolver)
    using Resolver = std::function<bool(const std::string& name, std::vector<uint32_t>& out)>;
    void SetResolver(Resolver resolver);

    /// Host port a listener actually bound (0 while unknown / failed)
    uint16_t ListenerHostPort(uint16_t socket) const;

private:
    enum class CommandType : uint8_t { Connect, Send, ShutdownWrite, Listen, UdpSend, Close, CloseAll, ConnectTls };
    struct Command
    {
        CommandType type = CommandType::Close;
        uint16_t socket = 0;
        NetEndpoint endpoint;
        std::vector<uint8_t> data;   ///< Send / UdpSend: the bytes; ConnectTls: the server name
    };

    enum class State : uint8_t { Connecting, Connected, Listening, Udp };
    struct HostSocket
    {
        netsock::Handle handle = netsock::kInvalid;
        State state = State::Connecting;
        std::deque<uint8_t> sendQueue;
        bool shutdownPending = false;   ///< FIN after the queue drains
        bool readClosed = false;        ///< peer FIN seen
        uint64_t connectDeadlineMs = 0;
        std::unique_ptr<HostTls> tls;   ///< a TLS connection: ciphertext on the socket, plaintext to the guest
        bool tlsUp = false;             ///< the handshake is done (Connected was sent)
        std::string tlsServer;          ///< the name the certificate is checked against (SNI), for the log
    };

    struct DnsJob
    {
        uint16_t socket = 0;
        NetEndpoint server;
        std::vector<uint8_t> query;
    };

    /// Queue a command for the worker and wake it (emulation thread)
    void Push(Command cmd);
    /// End the worker's poll now: one loopback datagram until the worker takes it
    void Wake();
    void Run();
    void RunResolver();
    void RunPinger();
    void Execute(Command& cmd);
    void Service(uint16_t id, HostSocket& s, const netsock::PollItem& item);
    void FlushSend(uint16_t id, HostSocket& s);
    /// TLS: drive the handshake, move ciphertext to the socket and plaintext to the guest
    void PumpTls(uint16_t id, HostSocket& s);
    void Drop(uint16_t id);
    void Emit(HostNetEvent ev);
    static uint64_t NowMs();

    Options _options;

    std::thread _worker;
    std::thread _resolverThread;
    std::atomic<bool> _stop{false};

    std::mutex _commandMutex;
    std::vector<Command> _commands;

    // The worker's wake-up socket (UDP on the loopback, sent to itself); kInvalid when the host refused it, then the
    // worker polls every 10 ms as before
    netsock::Handle _wake = netsock::kInvalid;
    uint16_t _wakePort = 0;
    std::atomic<bool> _wakePending{false};

    mutable std::mutex _eventMutex;
    std::deque<HostNetEvent> _events;

    std::mutex _dnsMutex;
    std::condition_variable _dnsCv;
    std::deque<DnsJob> _dnsJobs;
    Resolver _resolver;

    // Pings block for up to the timeout: their own worker, one at a time
    std::thread _pingThread;
    std::mutex _pingMutex;
    std::condition_variable _pingCv;
    std::deque<DnsJob> _pingJobs;   ///< same shape: socket, destination, the request
    static constexpr uint32_t kPingTimeoutMs = 2000;
    static constexpr size_t kMaxQueuedPings = 16;

    // Serial devices: one thread each (a COM handle is not pollable with the
    // sockets on Windows). The thread opens the device, reads with a short
    // timeout and writes what TcpSend queued
    struct SerialLink
    {
        std::thread thread;
        std::atomic<bool> stop{false};
        std::mutex sendMutex;                 ///< guards everything below
        std::deque<uint8_t> sendQueue;
        bool lineChanged = false;
        SerialLine line;
        bool linesChanged = false;
        bool rts = false, dtr = false;
        bool reportLines = false;             ///< poll CTS / DSR / RI / DCD (after the first SerialModemLines)
    };
    void RunSerial(uint16_t socket, std::string device, uint32_t baud, SerialLink* link);
    bool SerialSend(uint16_t socket, const uint8_t* data, uint32_t length);
    void CloseSerial(uint16_t socket);
    void CloseAllSerial();
    std::mutex _serialMutex;
    std::map<uint16_t, std::unique_ptr<SerialLink>> _serial;

    // Worker-thread state
    std::map<uint16_t, HostSocket> _sockets;
    uint16_t _nextAcceptedId = IHostNet::kFirstAcceptedId;
    mutable std::mutex _listenerPortMutex;
    std::map<uint16_t, uint16_t> _listenerPorts;
};
