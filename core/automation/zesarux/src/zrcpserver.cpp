#include "zrcpserver.h"
#include "zesaruxcondition.h"
#include "platform-sockets.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>

namespace zrcp
{
namespace
{
/// ZEsarUX MAX_BREAKPOINTS_CONDITIONS: breakpoint indexes 1..100
constexpr long kMaxBreakpoints = 100;

/// ASCII uppercase. DeZog matches "CALL"/"RST " (and the DZRP disassembly view
/// expects conventional casing), but our Z80 disassembler emits lowercase.
std::string toUpperAscii(std::string s)
{
    for (char& c : s)
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

std::string trimString(const std::string& s)
{
    size_t begin = 0;
    size_t end = s.size();
    while (begin < end && std::isspace(static_cast<unsigned char>(s[begin])))
        ++begin;
    while (end > begin && std::isspace(static_cast<unsigned char>(s[end - 1])))
        --end;
    return s.substr(begin, end - begin);
}

std::vector<std::string> splitWords(const std::string& s)
{
    std::vector<std::string> words;
    size_t pos = 0;
    while (pos < s.size())
    {
        while (pos < s.size() && std::isspace(static_cast<unsigned char>(s[pos])))
            ++pos;
        if (pos >= s.size())
            break;
        const size_t start = pos;
        while (pos < s.size() && !std::isspace(static_cast<unsigned char>(s[pos])))
            ++pos;
        words.push_back(s.substr(start, pos - start));
    }
    return words;
}

// ZEsarUX parse_string_to_number semantics: plain digits are decimal (that is
// what DeZog sends for read-memory/write-memory-raw/disassemble/set-register),
// "0x"/"#" prefix or trailing h/H mean hex (set-membreakpoint sends "<hex>h").
bool parseNumber(const std::string& token, long& out)
{
    std::string t = trimString(token);
    if (t.empty())
        return false;
    if (t[0] == '#')
        t = "0x" + t.substr(1);

    int base = 10;
    if (t.size() > 2 && t[0] == '0' && (t[1] == 'x' || t[1] == 'X'))
        base = 16;
    else if (t.back() == 'h' || t.back() == 'H')
    {
        t.pop_back();
        base = 16;
    }

    char* end = nullptr;
    const long value = std::strtol(t.c_str(), &end, base);
    if (end == t.c_str() || *end != '\0')
        return false;
    out = value;
    return true;
}

/// ZEsarUX's breakpoint index (remote.c: atoi, 1..MAX_BREAKPOINTS_CONDITIONS): false when out of range
bool parseBreakpointIndex(const std::string& token, long& out)
{
    out = std::strtol(token.c_str(), nullptr, 10);
    return out >= 1 && out <= kMaxBreakpoints;
}

/// ZEsarUX's argument split (util_parse_commands_argvc_comillas): words, a "quoted text" one word without the quotes
std::vector<std::string> splitQuotedArgs(const std::string& s)
{
    std::vector<std::string> args;
    size_t pos = 0;
    while (pos < s.size())
    {
        while (pos < s.size() && std::isspace(static_cast<unsigned char>(s[pos])))
            ++pos;
        if (pos >= s.size())
            break;
        std::string arg;
        if (s[pos] == '"')
        {
            const size_t close = s.find('"', pos + 1);
            arg = s.substr(pos + 1, (close == std::string::npos ? s.size() : close) - pos - 1);
            pos = close == std::string::npos ? s.size() : close + 1;
        }
        else
        {
            const size_t start = pos;
            while (pos < s.size() && !std::isspace(static_cast<unsigned char>(s[pos])))
                ++pos;
            arg = s.substr(start, pos - start);
        }
        args.push_back(arg);
    }
    return args;
}

bool parseYesNo(const std::string& token, bool fallback)
{
    const std::string upper = toUpperAscii(trimString(token));
    if (upper == "YES" || upper == "Y" || upper == "1" || upper == "TRUE")
        return true;
    if (upper == "NO" || upper == "N" || upper == "0" || upper == "FALSE")
        return false;
    return fallback;
}

// print_registers flag letters (order is load-bearing): S Z 5 H 3 P N C,
// '-' when the flag is clear.
std::string flagsToString(uint8_t flags)
{
    static const char kLetters[8] = {'S', 'Z', '5', 'H', '3', 'P', 'N', 'C'};
    std::string out(8, '-');
    for (int i = 0; i < 8; ++i)
        if (flags & (0x80 >> i))
            out[i] = kLetters[i];
    return out;
}

std::string hex4Upper(uint16_t value)
{
    char buf[8];
    std::snprintf(buf, sizeof(buf), "%04X", value);
    return buf;
}

std::string hex2Upper(uint8_t value)
{
    char buf[8];
    std::snprintf(buf, sizeof(buf), "%02X", value);
    return buf;
}

bool isRstOpcode(uint8_t opcode)
{
    return (opcode & 0xC7) == 0xC7;
}

bool isUnbankedMachine(dzrp::MachineType type)
{
    return type == dzrp::MachineType::ZX48K || type == dzrp::MachineType::ZX16K;
}

constexpr int kNextSlots = 8;
constexpr uint8_t kNextMmuRom = 0xFF;

// ZEsarUX's page of a Next 8K slot (tbblue.c tbblue_set_rom_page, debug.c 7265): RAM the MMU value, ROM 0x8000 | the
// ROM's 8K half (16K ROM * 2 + the slot's half). DeZog's ZxNext decoder maps a ROM word to bank 0xFC + (v & 3)
uint16_t nextMmuWord(int slot, const std::vector<uint8_t>& slots, uint8_t romSelect)
{
    const uint8_t v = slot < static_cast<int>(slots.size()) ? slots[slot] : 0;
    if (v == kNextMmuRom)
        return static_cast<uint16_t>(0x8000 | ((romSelect & 3) * 2 + (slot & 1)));
    return v;
}

// ZRCP MMU word for one 16 KB slot: 0x8000|romPage for ROM, else the RAM bank.
// DeZog parseSlots maps >= 0x8000 to bank 8+(v&1) (its ROM0/ROM1 encoding).
uint16_t mmuWordForSlot(int slot, const std::vector<uint8_t>& slots, bool unbanked)
{
    // dzrp getSlots() is DeZog's 48K model ({0, 1}); the ZEsarUX 48K page
    // layout is ROM0, bank 5, bank 2, bank 0.
    static const uint16_t kUnbanked[4] = {0x8000, 5, 2, 0};
    if (unbanked)
        return kUnbanked[slot];

    const uint8_t v = slot < static_cast<int>(slots.size()) ? slots[slot] : 0;
    // dzrp slot encoding (DezogDebugAdapter): 8 = ROM0 (128), 9 = ROM1 (48 BASIC), 0x80 + page another ROM page,
    // otherwise the RAM bank number
    if (slot == 0 && (v == 8 || v == 9))
        return static_cast<uint16_t>(0x8000 | (v - 8));
    if (slot == 0 && v >= 0x80)
        return static_cast<uint16_t>(0x8000 | (v & 0x7F));
    return v;
}

// Zone digit of the remote_disassemble address prefix: RAM bank / ROM page
// visible at addr. Always emitted so the prefix stays exactly 7 chars wide
// (DeZog slices mnemonic = substring(7, 7+4)).
int zoneDigitForAddr(uint16_t addr, const std::vector<uint8_t>& slots, bool unbanked)
{
    const uint16_t word = mmuWordForSlot(addr >> 14, slots, unbanked);
    return word >= 0x8000 ? (word & 1) : (word & 0xF);
}

std::string machineString(dzrp::MachineType type)
{
    // DeZog dispatches case-insensitively on "48k"/"128k" substrings. All
    // banked models report 128K (documented approximation for clones).
    // The Next is ZEsarUX's own name for it (utils.c): DeZog then takes its eight 8K slots
    if (type == dzrp::MachineType::ZXNEXT)
        return "ZX Spectrum Next";
    return isUnbankedMachine(type) ? "ZX Spectrum 48K" : "ZX Spectrum 128K";
}

// set-register NAME=<value> mapping onto dzrp::RegisterId (case-insensitive)
struct RegisterNameEntry
{
    const char* name;
    dzrp::RegisterId id;
};

const RegisterNameEntry kRegisterNames[] = {
    {"PC", dzrp::RegisterId::PC},   {"SP", dzrp::RegisterId::SP},
    {"AF", dzrp::RegisterId::AF},   {"BC", dzrp::RegisterId::BC},
    {"DE", dzrp::RegisterId::DE},   {"HL", dzrp::RegisterId::HL},
    {"IX", dzrp::RegisterId::IX},   {"IY", dzrp::RegisterId::IY},
    {"AF'", dzrp::RegisterId::AF2}, {"BC'", dzrp::RegisterId::BC2},
    {"DE'", dzrp::RegisterId::DE2}, {"HL'", dzrp::RegisterId::HL2},
    {"A", dzrp::RegisterId::A},     {"F", dzrp::RegisterId::F},
    {"B", dzrp::RegisterId::B},     {"C", dzrp::RegisterId::C},
    {"D", dzrp::RegisterId::D},     {"E", dzrp::RegisterId::E},
    {"H", dzrp::RegisterId::H},     {"L", dzrp::RegisterId::L},
    {"IXH", dzrp::RegisterId::IXH}, {"IXL", dzrp::RegisterId::IXL},
    {"IYH", dzrp::RegisterId::IYH}, {"IYL", dzrp::RegisterId::IYL},
    {"A'", dzrp::RegisterId::A2},   {"F'", dzrp::RegisterId::F2},
    {"B'", dzrp::RegisterId::B2},   {"C'", dzrp::RegisterId::C2},
    {"D'", dzrp::RegisterId::D2},   {"E'", dzrp::RegisterId::E2},
    {"H'", dzrp::RegisterId::H2},   {"L'", dzrp::RegisterId::L2},
    {"I", dzrp::RegisterId::I},     {"R", dzrp::RegisterId::R},
    {"IM", dzrp::RegisterId::IM},
};

// Number of recorded history entries (indices 0..size-1 are valid). Probed
// with an exponential + binary search over getHistoryEntry (no size API).
uint32_t probeHistorySize(dzrp::IDebugInterface* debug)
{
    if (!debug->isHistoryAvailable())
        return 0;
    if (!debug->getHistoryEntry(0).has_value())
        return 0;

    uint32_t lo = 0;  // highest known-valid index
    uint32_t hi = 2;  // lowest known-invalid index
    while (debug->getHistoryEntry(hi).has_value())
    {
        lo = hi;
        if (hi >= (1u << 25))
            return hi + 1;  // probe cap: enormous history, report what is verified
        hi <<= 1;
    }
    while (lo + 1 < hi)
    {
        const uint32_t mid = lo + (hi - lo) / 2;
        if (debug->getHistoryEntry(mid).has_value())
            lo = mid;
        else
            hi = mid;
    }
    return lo + 1;
}
}  // namespace

Server::Server(dzrp::IDebugInterface* debug, const ServerConfig& config)
    : m_debug(debug)
    , m_config(config)
{
}

Server::~Server()
{
    stop();
}

bool Server::start()
{
    if (m_running.load())
        return true;

    initializeSockets();

    m_listenSocket = socket(AF_INET, SOCK_STREAM, 0);
    if (m_listenSocket == INVALID_SOCKET)
    {
        std::cerr << "[ZRCP] Failed to create socket\n";
        return false;
    }
    setSocketNoInherit(m_listenSocket);

    // Reject a bind onto a port another live server already holds (see
    // platform-sockets.h - Windows' SO_REUSEADDR would otherwise let two
    // listeners share the port instead of failing bind())
    setListenSocketReuseAddr(m_listenSocket);

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(m_config.port);
    inet_pton(AF_INET, m_config.bindAddress.c_str(), &addr.sin_addr);

    if (bind(m_listenSocket, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0)
    {
        std::cerr << "[ZRCP] Failed to bind to port " << m_config.port << "\n";
        closeSocket(m_listenSocket);
        m_listenSocket = INVALID_SOCKET;
        return false;
    }

    socklen_t addrLen = sizeof(addr);
    getsockname(m_listenSocket, reinterpret_cast<sockaddr*>(&addr), &addrLen);
    m_actualPort = ntohs(addr.sin_port);

    if (listen(m_listenSocket, 1) < 0)
    {
        std::cerr << "[ZRCP] Failed to listen\n";
        closeSocket(m_listenSocket);
        m_listenSocket = INVALID_SOCKET;
        return false;
    }

    m_running.store(true);
    m_stopRequested.store(false);
    m_acceptThread = std::thread(&Server::acceptLoop, this);

    std::cout << "[ZRCP] Server listening on " << m_config.bindAddress
              << ":" << m_actualPort << "\n";
    return true;
}

void Server::stop()
{
    if (!m_running.load())
        return;

    m_stopRequested.store(true);

    // The accept/session loops poll their sockets with a 100 ms timeout and
    // re-check the stop flag, so joining completes within ~100 ms WITHOUT
    // closing sockets out from under blocking syscalls. close() on the listen
    // socket while the accept thread is INSIDE accept() deadlocks on Darwin
    // (close waits for the syscall's fd reference) - same fix as the DZRP
    // server (see dzrpserver.cpp Server::stop).
    if (m_acceptThread.joinable())
        m_acceptThread.join();

    // Safe now: no thread is using the sockets anymore.
    if (m_listenSocket != INVALID_SOCKET)
    {
        closeSocket(m_listenSocket);
        m_listenSocket = INVALID_SOCKET;
    }

    {
        std::lock_guard<std::mutex> lock(m_sessionMutex);
        if (m_clientSocket != INVALID_SOCKET)
        {
            closeSocket(m_clientSocket);
            m_clientSocket = INVALID_SOCKET;
        }
    }

    // Wake a blocked run-waiter (it re-checks m_stopRequested)
    {
        std::lock_guard<std::mutex> lock(m_runMutex);
        m_runCv.notify_all();
    }

    m_running.store(false);
    cleanupSockets();

    std::cout << "[ZRCP] Server stopped\n";
}

void Server::notifyPause(dzrp::BreakReason reason, uint16_t addr, uint8_t /*bank*/)
{
    std::lock_guard<std::mutex> lock(m_runMutex);
    m_runStopFlag = true;
    m_runReason = reason;
    m_runAddr = addr;
    m_runCv.notify_all();
}

void Server::acceptLoop()
{
    while (!m_stopRequested.load())
    {
        sockaddr_in clientAddr{};
        socklen_t clientLen = sizeof(clientAddr);

        // Poll with a timeout instead of a blocking accept(): Server::stop()
        // joins this thread BEFORE closing the listen socket, so the loop must
        // wake on the stop flag within one poll quantum (see dzrpserver.cpp
        // Server::acceptLoop).
        const int ready = waitForSocketRead(m_listenSocket, 100);
        if (ready < 0)
            break;  // listen socket error
        if (ready == 0)
            continue;  // timeout - re-check the stop flag

        SOCKET clientSock = accept(m_listenSocket,
                                reinterpret_cast<sockaddr*>(&clientAddr),
                                &clientLen);

        if (clientSock == INVALID_SOCKET)
        {
            if (m_stopRequested.load())
                break;
            continue;
        }
        setSocketNoInherit(clientSock);

        char clientIp[INET_ADDRSTRLEN];
        inet_ntop(AF_INET, &clientAddr.sin_addr, clientIp, sizeof(clientIp));
        std::cout << "[ZRCP] Client connected from " << clientIp << "\n";
        m_debug->onClientConnected(PeerAddressOf(clientSock));

        {
            std::lock_guard<std::mutex> lock(m_sessionMutex);
            m_clientSocket = clientSock;
        }

        sessionLoop(clientSock);

        // Session teardown: drop our breakpoint/watchpoint tables (the adapter
        // removed the emulator-owned ones in onSessionClosed) and reset state.
        for (auto& [id, entry] : m_breakpoints)
            uninstallBreakpoint(entry);
        m_breakpoints.clear();
        for (const WatchKey& watch : m_watchpoints)
            m_debug->removeWatchpoint(watch.addr, 0, watch.size,
                                      static_cast<dzrp::WatchAccess>(watch.access));
        m_watchpoints.clear();

        {
            std::lock_guard<std::mutex> lock(m_sessionMutex);
            if (m_clientSocket == clientSock)
            {
                closeSocket(m_clientSocket);
                m_clientSocket = INVALID_SOCKET;
            }
        }

        if (m_sessionOpened)
        {
            m_debug->onSessionClosed();
            m_sessionOpened = false;
        }
        m_enteredCpuStep = false;
        m_debugSettings = 0;
        m_historyEnabled = false;
        m_historyStarted = false;
        m_historyMaxSize = 32768;
        m_extendedStackEnabled = false;
        m_codeCoverageEnabled = false;

        std::cout << "[ZRCP] Client disconnected\n";
    }
}

void Server::sessionLoop(SOCKET clientSocket)
{
    const int session = static_cast<int>(clientSocket);  // the handlers below take the socket as an int
    m_pending.clear();  // nothing of a previous connection's answer
    // Welcome banner + prompt (DeZog waits for the prompt after connect)
    sendLine(session,
             "Welcome to " + m_config.serverName + " - ZEsarUX ZRCP " + SERVER_VERSION + " compatible debug server");
    sendPrompt(session);

    std::string recvBuffer;
    char tempBuf[4096];

    while (!m_stopRequested.load())
    {
        const int pollResult = waitForSocketRead(clientSocket, 100);
        if (pollResult < 0)
            break;
        // The user took control back at the GUI (execution arbiter design §6a): the client is told why, then dropped
        if (m_debug->controlTakenBack())
        {
            sendLine(session,
                     "Error. revoked_by_user: the user took control back (at the GUI or from a companion); this "
                     "debug session has ended. Do not reconnect without asking the user.");
            std::cout << "[ZRCP] The user took control back: closing the session\n";
            break;
        }
        if (pollResult == 0)
            continue;

        const ssize_t bytesRead =
            recv(clientSocket, tempBuf, sizeof(tempBuf), 0);
        if (bytesRead <= 0)
            break;

        recvBuffer.append(tempBuf, tempBuf + bytesRead);
        if (recvBuffer.size() > 65536)
            break;  // runaway line guard

        size_t newline;
        while ((newline = recvBuffer.find('\n')) != std::string::npos)
        {
            std::string line = recvBuffer.substr(0, newline);
            recvBuffer.erase(0, newline + 1);
            if (!line.empty() && line.back() == '\r')
                line.pop_back();

            if (!handleCommand(session, line))
                return;  // quit (prompt already sent)
            if (!sendPrompt(session))
                return;
        }
    }
}

/// region <Command dispatch>

bool Server::handleCommand(int sock, const std::string& line)
{
    // New response: sendPrompt decides from this flag whether the answer needs
    // a leading empty line (see there). Only this thread sends.
    m_answerHasData = false;

    // One-line trace: an unanswered command freezes DeZog's serialized queue
    // with no client-side hint, so keep the last command visible.
    std::string trace = line;
    if (trace.size() > 80)
        trace = trace.substr(0, 77) + "...";
    std::cout << "[ZRCP] cmd: " << trace << "\n";

    const size_t spacePos = line.find(' ');
    const std::string cmd =
        (spacePos == std::string::npos) ? line : line.substr(0, spacePos);
    std::string params =
        (spacePos == std::string::npos) ? std::string() : line.substr(spacePos + 1);
    while (!params.empty() && params[0] == ' ')
        params.erase(params.begin());
    const std::vector<std::string> words = splitWords(params);

    if (cmd.empty())
        return true;  // blank line: ack (prompt only)

    if (cmd == "quit")
    {
        sendPrompt(sock);  // client waits for the prompt before closing
        return false;
    }
    if (cmd == "close-all-menus")
        return true;
    if (cmd == "about")
    {
        sendLine(sock, m_config.serverName + " ZRCP debug server (ZEsarUX " +
                          SERVER_VERSION + " wire compatible)");
        return true;
    }
    if (cmd == "get-version")
    {
        sendLine(sock, SERVER_VERSION);
        return true;
    }
    if (cmd == "set-debug-settings")
    {
        long value = 0;
        if (!parseNumber(params, value))
        {
            sendLine(sock, "ERROR. No parameter set");
            return true;
        }
        m_debugSettings = static_cast<unsigned>(value);
        return true;
    }
    if (cmd == "hard-reset-cpu")
    {
        sendLog(sock, "hard-reset-cpu ignored: machine resets are owned by the host emulator");
        return true;
    }
    if (cmd == "enter-cpu-step")
    {
        if (!m_sessionOpened)
        {
            if (!m_debug->waitForTarget(2000))
            {
                sendLine(sock, "Error. Can not enter cpu step mode");
                return true;
            }
            // ZEsarUX pauses the core when entering cpu-step mode; the adapter
            // does the same (broadcast so the host UI reflects the pause).
            m_debug->onSessionOpened();
            m_sessionOpened = true;
        }
        m_enteredCpuStep = true;
        return true;
    }
    if (cmd == "exit-cpu-step")
    {
        m_enteredCpuStep = false;
        return true;  // staying paused; session close resumes the target
    }
    if (cmd == "get-current-machine")
    {
        sendLine(sock, machineString(m_debug->getMachineType()));
        return true;
    }
    if (cmd == "smartload" || cmd == "load")
    {
        sendLog(sock, "load request ignored ('" + params +
                          "'): program loading is owned by the host emulator");
        return true;
    }
    if (cmd == "get-registers")
    {
        sendLine(sock, buildRegistersLine(m_debug->getRegisters(), m_debug->getSlots()));
        return true;
    }
    if (cmd == "set-register")
    {
        handleSetRegister(sock, params);
        return true;
    }
    if (cmd == "read-memory")
    {
        handleReadMemory(sock, words);
        return true;
    }
    if (cmd == "write-memory-raw")
    {
        handleWriteMemoryRaw(sock, words);
        return true;
    }
    if (cmd == "disassemble")
    {
        handleDisassemble(sock, words);
        return true;
    }
    if (cmd == "cpu-step")
    {
        handleCpuStep(sock);
        return true;
    }
    if (cmd == "cpu-step-over")
    {
        handleCpuStepOver(sock);
        return true;
    }
    if (cmd == "run")
    {
        // Options (verbose/limit/...) are accepted and ignored; DeZog sends
        // the plain command. The "Running until" line must go out before any
        // client interrupt (DeZog refuses to interrupt before seeing it).
        if (!m_enteredCpuStep)
        {
            sendLine(sock, "Error. You must first enter cpu-step mode");
            return true;
        }
        // Sent now, not with the prompt at the stop: the client waits for it before it may interrupt
        sendLine(sock, "Running until a breakpoint, key press or data sent, menu opening or other event");
        if (!flushPending(sock))
            return false;  // broken socket: do not start an uninterruptable run
        runUntilStop(sock);
        return true;
    }
    if (cmd == "set-breakpointaction")
    {
        // No action support (the breakpoint stops); the entry is created by set-breakpoint
        long id = 0;
        if (!words.empty() && !parseBreakpointIndex(words[0], id))
            sendLine(sock, "Error. Index out of range");
        return true;
    }
    if (cmd == "set-breakpoint")
    {
        handleSetBreakpoint(sock, words, params);
        return true;
    }
    if (cmd == "set-breakpointpasscount")
    {
        // ZEsarUX debug_set_breakpoint_passcount: the count and its counter back to 0
        long id = 0;
        long count = 0;
        if (!words.empty() && !parseBreakpointIndex(words[0], id))
        {
            sendLine(sock, "Error. Index out of range");
            return true;
        }
        if (words.size() >= 2 && parseNumber(words[1], count))
        {
            BreakpointEntry& entry = m_breakpoints[static_cast<uint16_t>(id)];
            entry.passCount = static_cast<uint32_t>(count);
            entry.hitCount = 0;
        }
        return true;
    }
    if (cmd == "enable-breakpoint")
    {
        long id = 0;
        if (!words.empty() && !parseBreakpointIndex(words[0], id))
            sendLine(sock, "Error. Index out of range");
        else if (!words.empty())
        {
            BreakpointEntry& entry = m_breakpoints[static_cast<uint16_t>(id)];
            entry.enabled = true;
            installBreakpoint(entry);
        }
        return true;
    }
    if (cmd == "disable-breakpoint")
    {
        // Init sends 100 of these; unknown ids are silently tolerated.
        long id = 0;
        if (!words.empty() && !parseBreakpointIndex(words[0], id))
            sendLine(sock, "Error. Index out of range");
        else if (!words.empty())
        {
            auto it = m_breakpoints.find(static_cast<uint16_t>(id));
            if (it != m_breakpoints.end())
            {
                it->second.enabled = false;
                uninstallBreakpoint(it->second);
            }
        }
        return true;
    }
    if (cmd == "enable-breakpoints")
    {
        for (auto& [id, entry] : m_breakpoints)
        {
            entry.enabled = true;
            installBreakpoint(entry);
        }
        return true;
    }
    if (cmd == "disable-breakpoints")
    {
        for (auto& [id, entry] : m_breakpoints)
        {
            entry.enabled = false;
            uninstallBreakpoint(entry);
        }
        return true;
    }
    if (cmd == "clear-membreakpoints")
    {
        for (const WatchKey& watch : m_watchpoints)
            m_debug->removeWatchpoint(watch.addr, 0, watch.size,
                                      static_cast<dzrp::WatchAccess>(watch.access));
        m_watchpoints.clear();
        return true;
    }
    if (cmd == "set-membreakpoint")
    {
        handleSetMembreakpoint(sock, words);
        return true;
    }
    if (cmd == "cpu-history")
    {
        handleCpuHistory(sock, words);
        return true;
    }
    if (cmd == "extended-stack")
    {
        handleExtendedStack(sock, words);
        return true;
    }
    if (cmd == "cpu-code-coverage")
    {
        // Coverage data is not recorded (documented limitation).
        if (!words.empty())
        {
            if (words[0] == "enabled" && words.size() >= 2)
            {
                if (words[1] != "get")
                    m_codeCoverageEnabled = parseYesNo(words[1], m_codeCoverageEnabled);
            }
            // "enabled get", "get" and "clear" answer with nothing
        }
        return true;
    }
    if (cmd == "get-memory-pages")
    {
        const bool unbanked = isUnbankedMachine(m_debug->getMachineType());
        const std::vector<uint8_t> slots = m_debug->getSlots();
        // e.g. "RO1 RA5 RA2 RA0 " - one token per 16 KB page, each followed by
        // a space (DeZog counts split(' ').length - 1 tokens)
        std::string out;
        if (m_debug->getMachineType() == dzrp::MachineType::ZXNEXT)
        {
            // ZEsarUX's tbblue short names: "O<rom half>" / "A<8K bank>" per 8K slot
            const uint8_t rom = m_debug->nextRomSelect();
            for (int slot = 0; slot < kNextSlots; ++slot)
            {
                const uint16_t word = nextMmuWord(slot, slots, rom);
                out += word >= 0x8000 ? "O" : "A";
                out += std::to_string(word >= 0x8000 ? (word & 0x7F) : word);
                out += ' ';
            }
            sendLine(sock, out);
            return true;
        }
        for (int slot = 0; slot < 4; ++slot)
        {
            const uint16_t word = mmuWordForSlot(slot, slots, unbanked);
            out += word >= 0x8000 ? "RO" : "RA";
            out += std::to_string(word >= 0x8000 ? (word & 0x7F) : word);
            out += ' ';
        }
        sendLine(sock, out);
        return true;
    }
    if (cmd == "get-tstates-partial")
    {
        sendLine(sock, "0");  // no t-states counter in the Emulator API
        return true;
    }
    if (cmd == "reset-tstates-partial")
        return true;
    if (cmd == "get-cpu-frequency")
    {
        sendLine(sock, "3500000");  // CPU_CLOCK_RATE of the ZX Spectrum models
        return true;
    }

    if (cmd == "write-memory")
    {
        handleWriteMemory(sock, words);
        return true;
    }
    if (cmd == "hexdump")
    {
        handleHexdump(sock, words);
        return true;
    }
    if (cmd == "load-binary")
    {
        handleLoadBinary(sock, params);
        return true;
    }
    if (cmd == "snapshot-save" || cmd == "snapshot-load")
    {
        // ZEsarUX takes the rest of the line as the file name
        const std::string error = cmd == "snapshot-save" ? m_debug->saveSnapshotFile(params)
                                                          : m_debug->loadSnapshotFile(params);
        if (!error.empty())
            sendLine(sock, "ERROR. " + error);
        return true;
    }
    if (cmd == "get-breakpoints")
    {
        handleGetBreakpoints(sock, words);
        return true;
    }
    if (cmd == "tbblue-get-register" || cmd == "tbblue-set-register")
    {
        handleTbblueRegister(sock, cmd == "tbblue-set-register", words);
        return true;
    }

    sendLine(sock, "Unknown command");
    return true;
}

void Server::handleWriteMemory(int sock, const std::vector<std::string>& words)
{
    // ZEsarUX: write-memory <address> <value> [<value> ...], each value a byte at the next address
    if (words.empty())
    {
        sendLine(sock, "ERROR. No parameters set");
        return;
    }
    long addr = 0;
    if (!parseNumber(words[0], addr))
    {
        sendLine(sock, "ERROR. Invalid address");
        return;
    }
    std::vector<uint8_t> data;
    for (size_t i = 1; i < words.size(); ++i)
    {
        long value = 0;
        if (!parseNumber(words[i], value))
        {
            sendLine(sock, "ERROR. Invalid value");
            return;
        }
        data.push_back(static_cast<uint8_t>(value & 0xFF));
    }
    if (!data.empty())
        m_debug->writeMemory(static_cast<uint16_t>(addr & 0xFFFF), data);
}

void Server::handleHexdump(int sock, const std::vector<std::string>& words)
{
    // ZEsarUX remote_hexdump: "  8000H 01 02 ... 0F  |ascii|" per 16 bytes (the address 6 wide, 4 digits on the
    // 64K mapped zone), a short last line padded with "   " per missing byte
    long addr = 0;
    long length = 0;
    if (words.size() != 2 || !parseNumber(words[0], addr) || !parseNumber(words[1], length))
    {
        sendLine(sock, "ERROR. Needs two parameters");
        return;
    }
    for (; length > 0; length -= 16, addr += 16)
    {
        const int count = length > 16 ? 16 : static_cast<int>(length);
        const std::vector<uint8_t> bytes = m_debug->readMemory(static_cast<uint16_t>(addr & 0xFFFF),
                                                               static_cast<uint16_t>(count));
        std::string line = "  " + hex4Upper(static_cast<uint16_t>(addr & 0xFFFF)) + "H ";
        for (int i = 0; i < count; ++i)
            line += hex2Upper(i < static_cast<int>(bytes.size()) ? bytes[i] : 0) + " ";
        for (int i = count; i < 16; ++i)
            line += "   ";
        line += " |";
        for (int i = 0; i < count; ++i)
        {
            const uint8_t c = i < static_cast<int>(bytes.size()) ? bytes[i] : 0;
            line += (c < 32 || c > 126) ? '.' : static_cast<char>(c);
        }
        line += "|";
        if (!sendLine(sock, line))
            return;
    }
}

void Server::handleLoadBinary(int sock, const std::string& params)
{
    // ZEsarUX load_binary_file: <file> <address> <length>, length 0 = the whole file; written through the CPU's
    // memory map (wrapping at 64K). DeZog's loadObj sends load-binary "<path>" <address> 0
    const std::vector<std::string> args = splitQuotedArgs(params);
    if (args.size() < 3)
    {
        sendLine(sock, "ERROR. Needs three parameters");
        return;
    }
    long addr = 0;
    long length = 0;
    if (!parseNumber(args[1], addr) || !parseNumber(args[2], length) || length < 0)
    {
        sendLine(sock, "ERROR loading file");
        return;
    }
    std::FILE* file = std::fopen(args[0].c_str(), "rb");
    if (!file)
    {
        sendLine(sock, "ERROR loading file");
        return;
    }
    constexpr long kWholeFile = 4 * 1024 * 1024;  // ZEsarUX's cap for length 0
    if (length == 0)
        length = kWholeFile;
    std::vector<uint8_t> data;
    int c;
    while (static_cast<long>(data.size()) < length && (c = std::fgetc(file)) != EOF)
        data.push_back(static_cast<uint8_t>(c));
    std::fclose(file);
    // One write per 64K wrap (the adapter writes a run in one tool edit)
    for (size_t done = 0; done < data.size();)
    {
        const uint16_t at = static_cast<uint16_t>((addr + static_cast<long>(done)) & 0xFFFF);
        const size_t chunk = std::min<size_t>(data.size() - done, 0x10000 - at);
        m_debug->writeMemory(at, std::vector<uint8_t>(data.begin() + static_cast<std::ptrdiff_t>(done),
                                                      data.begin() + static_cast<std::ptrdiff_t>(done + chunk)));
        done += chunk;
    }
}

void Server::handleGetBreakpoints(int sock, const std::vector<std::string>& words)
{
    // ZEsarUX remote_get_breakpoints: "Breakpoints: On", then "Enabled N: cond" / "Disabled N: None" per index
    long first = 1;
    long items = kMaxBreakpoints;
    if (!words.empty())
    {
        if (!parseNumber(words[0], first) || first < 1 || first > kMaxBreakpoints)
        {
            sendLine(sock, "ERROR. Index out of range");
            return;
        }
        items = 1;
        if (words.size() > 1)
            parseNumber(words[1], items);
    }
    std::string out = "Breakpoints: On\n";
    for (long i = first; i <= kMaxBreakpoints && i < first + items; ++i)
    {
        auto it = m_breakpoints.find(static_cast<uint16_t>(i));
        const bool enabled = it != m_breakpoints.end() && it->second.enabled;
        const std::string condition = it != m_breakpoints.end() ? it->second.condition : std::string();
        out += (enabled ? "Enabled " : "Disabled ") + std::to_string(i) + ": " +
               (condition.empty() ? std::string("None") : condition) + "\n";
    }
    out.pop_back();
    sendLine(sock, out);
}

void Server::handleTbblueRegister(int sock, bool set, const std::vector<std::string>& words)
{
    // ZEsarUX: tbblue-get-register <n> -> "%02XH"; tbblue-set-register <n> <value> (DeZog's setSlot: NR #50 + slot)
    if (m_debug->getMachineType() != dzrp::MachineType::ZXNEXT)
    {
        sendLine(sock, "ERROR. Machine is not TBBlue");
        return;
    }
    long reg = 0;
    long value = 0;
    if (words.size() < (set ? 2u : 1u))
    {
        sendLine(sock, set ? "ERROR. Needs two parameters" : "ERROR. No parameter set");
        return;
    }
    if (!parseNumber(words[0], reg) || reg < 0 || reg > 255 ||
        (set && (!parseNumber(words[1], value) || value < 0 || value > 255)))
    {
        sendLine(sock, "ERROR. Out of range");
        return;
    }
    if (set)
        m_debug->writeNextReg(static_cast<uint8_t>(reg), static_cast<uint8_t>(value));
    else
        sendLine(sock, hex2Upper(m_debug->readNextReg(static_cast<uint8_t>(reg))) + "H");
}

void Server::handleSetRegister(int sock, const std::string& params)
{
    const size_t eq = params.find('=');
    if (eq == std::string::npos)
    {
        sendLine(sock, "Error. Unknown parameter");
        return;
    }

    const std::string name = toUpperAscii(trimString(params.substr(0, eq)));
    long value = 0;
    if (!parseNumber(params.substr(eq + 1), value))
    {
        sendLine(sock, "Error. Unknown parameter");
        return;
    }

    // IFF1/IFF2 are not modeled: acknowledge and ignore (ZEsarUX-style parity)
    if (name == "IFF1" || name == "IFF2")
        return;

    for (const RegisterNameEntry& entry : kRegisterNames)
    {
        if (name == entry.name)
        {
            m_debug->setRegister(entry.id, static_cast<uint16_t>(value & 0xFFFF));
            return;
        }
    }
    sendLine(sock, "Error. Unknown register " + name);
}

void Server::handleReadMemory(int sock, const std::vector<std::string>& words)
{
    long addr = 0;
    long len = 1;
    if (words.empty() || !parseNumber(words[0], addr))
    {
        sendLine(sock, "ERROR. No parameter set");
        return;
    }
    if (words.size() >= 2 && !parseNumber(words[1], len))
        len = 1;
    if (len < 0)
        len = 0;
    if (len > 65536)
    {
        // One 64K address space is all there is (DeZog fetches it whole for
        // its disassembly view: read-memory 0 65536).
        sendLine(sock, "Error. Invalid length");
        return;
    }

    // readMemory() takes a uint16_t length and wraps addresses itself - read
    // in chunks so a full 64K request (length 65536 truncates to 0 as uint16)
    // still yields exactly len bytes.
    std::vector<uint8_t> data;
    data.reserve(static_cast<size_t>(len));
    uint16_t cursor = static_cast<uint16_t>(addr);
    for (long remaining = len; remaining > 0;)
    {
        const uint16_t chunk = static_cast<uint16_t>(remaining < 0xFFFF ? remaining : 0xFFFF);
        const std::vector<uint8_t> part = m_debug->readMemory(cursor, chunk);
        data.insert(data.end(), part.begin(), part.end());
        cursor = static_cast<uint16_t>(cursor + chunk);
        remaining -= chunk;
    }
    std::string hex;
    hex.reserve(data.size() * 2);
    for (uint8_t byte : data)
        hex += hex2Upper(byte);
    sendLine(sock, hex);
}

void Server::handleWriteMemoryRaw(int sock, const std::vector<std::string>& words)
{
    if (words.size() < 2)
    {
        sendLine(sock, "ERROR. No parameter set");
        return;
    }

    long addr = 0;
    if (!parseNumber(words[0], addr))
    {
        sendLine(sock, "ERROR. No parameter set");
        return;
    }

    std::string hex;
    for (size_t i = 1; i < words.size(); ++i)
        hex += words[i];
    if (hex.size() % 2 != 0 ||
        hex.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos)
    {
        sendLine(sock, "Error. Invalid data");
        return;
    }

    std::vector<uint8_t> data;
    data.reserve(hex.size() / 2);
    for (size_t i = 0; i < hex.size(); i += 2)
        data.push_back(static_cast<uint8_t>(std::strtoul(hex.substr(i, 2).c_str(), nullptr, 16)));

    m_debug->writeMemory(static_cast<uint16_t>(addr), data);
}

void Server::handleDisassemble(int sock, const std::vector<std::string>& words)
{
    uint16_t addr = m_debug->getRegisters().pc;
    if (!words.empty())
    {
        long value = 0;
        if (!parseNumber(words[0], value))
        {
            sendLine(sock, "Error. Invalid address");
            return;
        }
        addr = static_cast<uint16_t>(value);
    }
    long count = 1;
    if (words.size() >= 2 && !parseNumber(words[1], count))
        count = 1;
    if (count < 1)
        count = 1;
    if (count > 4096)
        count = 4096;

    const std::vector<uint8_t> slots = m_debug->getSlots();
    for (long i = 0; i < count; ++i)
    {
        sendLine(sock, buildDisassemblyLine(addr, slots));
        uint8_t len = 0;
        m_debug->disassembleInstruction(addr, &len);
        addr = static_cast<uint16_t>(addr + (len ? len : 1));
    }
}

void Server::handleCpuStep(int sock)
{
    if (!m_enteredCpuStep)
    {
        sendLine(sock, "Error. You must first enter cpu-step mode");
        return;
    }
    if (!m_debug->stepOnce())
    {
        sendLine(sock, "Error. You must first enter cpu-step mode");
        return;
    }
    sendStepOutput(sock);
}

void Server::handleCpuStepOver(int sock)
{
    if (!m_enteredCpuStep)
    {
        sendLine(sock, "Error. You must first enter cpu-step mode");
        return;
    }

    const uint16_t pc = m_debug->getRegisters().pc;
    uint8_t len = 0;
    const std::string mnemonic = toUpperAscii(m_debug->disassembleInstruction(pc, &len));

    // ZEsarUX cpu-step-over: CALL/RST run until the instruction after them
    // (temporary breakpoint); block-repeats (LDIR...) run until PC changes;
    // everything else is a single step.
    if (mnemonic.rfind("CALL", 0) == 0 || mnemonic.rfind("RST", 0) == 0)
    {
        if (len == 0)
            len = fallbackInstructionLength(pc);
        const uint16_t adapterId =
            m_debug->addBreakpoint(static_cast<uint16_t>(pc + len), 0, "", true);
        // Step-over output is just regs+disassembly: no "Running until"
        // banner and no "Breakpoint fired" echo (ZEsarUX parity)
        runUntilStop(sock, false);
        if (adapterId)
            m_debug->removeBreakpoint(adapterId);
        m_debug->clearTemporaryBreakpoints();
        return;
    }

    const bool blockRepeat = mnemonic.rfind("LDIR", 0) == 0 ||
                             mnemonic.rfind("LDDR", 0) == 0 ||
                             mnemonic.rfind("CPIR", 0) == 0 ||
                             mnemonic.rfind("CPDR", 0) == 0;
    if (blockRepeat)
    {
        // One step executes one repetition; step until the whole block
        // instruction finishes (PC advances), with a safety cap.
        for (uint32_t i = 0; i < 65536 && m_debug->stepOnce(); ++i)
        {
            if (m_debug->getRegisters().pc != pc)
                break;
        }
    }
    else if (!m_debug->stepOnce())
    {
        sendLine(sock, "Error. You must first enter cpu-step mode");
        return;
    }
    sendStepOutput(sock);
}

void Server::handleSetBreakpoint(int sock, const std::vector<std::string>& words,
                                 const std::string& params)
{
    if (words.empty())
    {
        sendLine(sock, "Error. No parameters set");
        return;
    }
    long id = 0;
    if (!parseBreakpointIndex(words[0], id))
    {
        sendLine(sock, "Error. Index out of range");
        return;
    }

    // Condition = everything after the id (may contain spaces)
    std::string condition;
    const size_t spacePos = params.find(' ');
    if (spacePos != std::string::npos)
        condition = trimString(params.substr(spacePos + 1));

    BreakpointEntry& entry = m_breakpoints[static_cast<uint16_t>(id)];
    uninstallBreakpoint(entry);
    entry.condition = condition;
    // ZEsarUX remote_set_breakpoint -> debug_set_breakpoint(index, condition, 0): the pass count goes with it
    entry.passCount = 0;
    entry.hitCount = 0;

    // DeZog's removal idiom: set-breakpoint <id> 0. A plain numeric
    // condition never fires in ZEsarUX either - drop it silently
    long neverFires = 0;
    if (!condition.empty() && parseNumber(condition, neverFires))
    {
        entry.conditionRest.clear();
        entry.hasAddress = false;
        return;
    }

    uint16_t addr = 0;
    std::string rest;
    if (extractPcLiteral(condition, addr, rest))
    {
        // DeZog address breakpoint: "PC=<hex>h [and ROM=n] [and RAM=bank] ..."
        entry.addr = addr;
        entry.conditionRest = rest;
        entry.hasAddress = true;
    }
    else
    {
        // No PC literal: DeZog's step-over sends "SP>=<sp>" and step-out sends
        // "PC=PEEKW(SP-2) AND SP>=<bpSp>". Resolve the stop address now and
        // re-evaluate the full condition on every hit.
        entry.conditionRest = condition;
        entry.hasAddress = resolveConditionAddress(condition, entry.addr);
        if (!entry.hasAddress)
        {
            sendLog(sock, "breakpoint " + std::to_string(id) +
                              " has no address condition and can not fire: '" +
                              condition + "'");
        }
    }

    if (entry.enabled && entry.hasAddress)
        installBreakpoint(entry);
}

void Server::handleSetMembreakpoint(int sock, const std::vector<std::string>& words)
{
    if (words.size() < 2)
    {
        sendLine(sock, "ERROR. No parameter set");
        return;
    }

    long addr = 0;
    long type = 0;
    if (!parseNumber(words[0], addr) || !parseNumber(words[1], type))
    {
        sendLine(sock, "Error. Invalid parameter");
        return;
    }
    long size = 1;
    if (words.size() >= 3 && !parseNumber(words[2], size))
        size = 1;
    if (size < 1)
        size = 1;

    if (type == 0)
    {
        // Remove: match by address + size (DeZog forgets the access type)
        for (auto it = m_watchpoints.begin(); it != m_watchpoints.end(); ++it)
        {
            if (it->addr == (addr & 0xFFFF) && it->size == (size & 0xFFFF))
            {
                m_debug->removeWatchpoint(it->addr, 0, it->size,
                                          static_cast<dzrp::WatchAccess>(it->access));
                m_watchpoints.erase(it);
                break;
            }
        }
        return;
    }

    dzrp::WatchAccess access;
    if (type == 1)
        access = dzrp::WatchAccess::READ;
    else if (type == 2)
        access = dzrp::WatchAccess::WRITE;
    else if (type == 3)
        access = dzrp::WatchAccess::READ_WRITE;
    else
    {
        sendLine(sock, "Error. Invalid type");
        return;
    }

    const uint16_t watchAddr = static_cast<uint16_t>(addr & 0xFFFF);
    const uint16_t watchSize = static_cast<uint16_t>(size & 0xFFFF);
    if (m_debug->addWatchpoint(watchAddr, 0, watchSize, access))
    {
        WatchKey key;
        key.addr = watchAddr;
        key.size = watchSize;
        key.access = static_cast<uint8_t>(access);
        m_watchpoints.push_back(key);
    }
    else
    {
        sendLine(sock, "Error. Can not set memory breakpoint");
    }
}

void Server::handleCpuHistory(int sock, const std::vector<std::string>& words)
{
    const std::string sub = words.empty() ? std::string() : words[0];
    const std::string value = words.size() >= 2 ? words[1] : std::string();

    if (sub == "enabled")
    {
        m_historyEnabled = parseYesNo(value, m_historyEnabled);
        return;
    }
    if (sub == "started")
    {
        m_historyStarted = parseYesNo(value, m_historyStarted);
        return;
    }
    if (sub == "set-max-size")
    {
        long size = 0;
        if (parseNumber(value, size) && size >= 0)
            m_historyMaxSize = static_cast<unsigned>(size);
        return;
    }
    if (sub == "clear")
        return;  // ring buffer clear is not exposed; harmless no-op
    if (sub == "ignrephalt" || sub == "ignrepldxr")
        return;
    if (sub == "is-enabled")
    {
        sendLine(sock, m_historyEnabled ? "1" : "0");
        return;
    }
    if (sub == "is-started")
    {
        sendLine(sock, m_historyStarted ? "1" : "0");
        return;
    }
    if (sub == "get-size")
    {
        sendLine(sock, std::to_string(probeHistorySize(m_debug)));
        return;
    }
    if (sub == "get-max-size")
    {
        sendLine(sock, std::to_string(m_historyMaxSize));
        return;
    }
    if (sub == "get")
    {
        long index = 0;
        if (!parseNumber(value, index) || index < 0)
        {
            sendLine(sock, "ERROR: index out of range");
            return;
        }
        const std::optional<dzrp::IDebugInterface::HistoryEntry> entry =
            m_debug->getHistoryEntry(static_cast<uint32_t>(index));
        if (!entry.has_value())
        {
            // Exact ZEsarUX error text; DeZog checks substring(0,5)=="error"
            sendLine(sock, "ERROR: index out of range");
            return;
        }
        sendLine(sock, buildHistoryLine(*entry, entry->slots));
        return;
    }
    sendLine(sock, "Error. Unknown parameter");
}

void Server::handleExtendedStack(int sock, const std::vector<std::string>& words)
{
    const std::string sub = words.empty() ? std::string() : words[0];

    if (sub == "enabled")
    {
        m_extendedStackEnabled =
            parseYesNo(words.size() >= 2 ? words[1] : std::string(), m_extendedStackEnabled);
        return;
    }
    if (sub == "clear")
        return;
    if (sub == "get")
    {
        if (!m_extendedStackEnabled)
        {
            sendLine(sock, "Error. It's not enabled");
            return;
        }
        long count = 0;
        if (words.size() < 2 || !parseNumber(words[1], count) || count < 0)
        {
            sendLine(sock, "ERROR. No parameter set");
            return;
        }
        if (count > 4096)
            count = 4096;

        // Optional second parameter: stack start address (defaults to SP)
        uint16_t sp = m_debug->getRegisters().sp;
        if (words.size() >= 3)
        {
            long start = 0;
            if (parseNumber(words[2], start))
                sp = static_cast<uint16_t>(start);
        }

        for (long i = 0; i < count; ++i)
        {
            const uint16_t addr = static_cast<uint16_t>(sp + 2 * i);
            const uint16_t value =
                static_cast<uint16_t>(readMemByte(addr) | (readMemByte(static_cast<uint16_t>(addr + 1)) << 8));

            // ZEsarUX tracks the type per pushed value; we approximate with
            // the same opcode heuristics DeZog's stack view uses.
            const char* type = "push";
            if (readMemByte(static_cast<uint16_t>(value - 3)) == 0xCD)
                type = "call";
            else if (isRstOpcode(readMemByte(static_cast<uint16_t>(value - 1))))
                type = "rst";
            sendLine(sock, hex4Upper(value) + "H " + type);
        }
        return;
    }
    sendLine(sock, "Error. Unknown parameter");
}

/// endregion </Command dispatch>

/// region <Wire formatting>

std::string Server::buildMmuString(const std::vector<uint8_t>& slots)
{
    const bool unbanked = isUnbankedMachine(m_debug->getMachineType());
    std::string out;
    out.reserve(32);
    char buf[8];
    if (m_debug->getMachineType() == dzrp::MachineType::ZXNEXT)
    {
        // Eight 8K slots (ZEsarUX print_registers on tbblue)
        const uint8_t rom = m_debug->nextRomSelect();
        for (int slot = 0; slot < kNextSlots; ++slot)
        {
            std::snprintf(buf, sizeof(buf), "%04x", nextMmuWord(slot, slots, rom));
            out += buf;
        }
        return out;
    }
    // First 4 groups = the 16 KB slots (all DeZog parses); groups 5-8 repeat
    // them, contiguous %04x words like print_registers
    for (int rep = 0; rep < 2; ++rep)
    {
        for (int slot = 0; slot < 4; ++slot)
        {
            std::snprintf(buf, sizeof(buf), "%04x", mmuWordForSlot(slot, slots, unbanked));
            out += buf;
        }
    }
    return out;
}

std::string Server::buildRegistersLine(const dzrp::IDebugInterface::Registers& regs,
                                       const std::vector<uint8_t>& slots)
{
    // Byte-exact print_registers format (field order is load-bearing for
    // DeZog's memoized indexOf offsets; note the TWO spaces after R=)
    char buf[512];
    std::snprintf(buf, sizeof(buf),
                  "PC=%04x SP=%04x AF=%04x BC=%04x HL=%04x DE=%04x IX=%04x IY=%04x "
                  "AF'=%04x BC'=%04x HL'=%04x DE'=%04x I=%02x R=%02x  F=%s F'=%s "
                  "MEMPTR=%04x IM%d IFF-- VPS: 50 MMU=%s",
                  regs.pc, regs.sp, regs.af, regs.bc, regs.hl, regs.de, regs.ix, regs.iy,
                  regs.af2, regs.bc2, regs.hl2, regs.de2, regs.i, regs.r,
                  flagsToString(regs.af & 0xFF).c_str(),
                  flagsToString(regs.af2 & 0xFF).c_str(),
                  0 /* MEMPTR not modeled */, regs.im,
                  buildMmuString(slots).c_str());
    return buf;
}

std::string Server::buildHistoryLine(const dzrp::IDebugInterface::HistoryEntry& entry,
                                     const std::vector<uint8_t>& slots)
{
    // Byte-exact cpu_history_legacy_regs_bin_to_string format: no F=/MEMPTR/VPS,
    // (PC) = 4 opcode bytes in memory order, (SP) hi-lo, trailing space after
    // the MMU groups (ZEsarUX appends modified-memory info there)
    char buf[512];
    std::snprintf(buf, sizeof(buf),
                  "PC=%04x SP=%04x AF=%04x BC=%04x HL=%04x DE=%04x IX=%04x IY=%04x "
                  "AF'=%04x BC'=%04x HL'=%04x DE'=%04x I=%02x R=%02x IM%d IFF-- "
                  "(PC)=%02x%02x%02x%02x (SP)=%02x%02x MMU=%s ",
                  entry.regs.pc, entry.regs.sp, entry.regs.af, entry.regs.bc,
                  entry.regs.hl, entry.regs.de, entry.regs.ix, entry.regs.iy,
                  entry.regs.af2, entry.regs.bc2, entry.regs.hl2, entry.regs.de2,
                  entry.regs.i, entry.regs.r, entry.regs.im,
                  entry.opcodes[0], entry.opcodes[1], entry.opcodes[2], entry.opcodes[3],
                  (entry.spContent >> 8) & 0xFF, entry.spContent & 0xFF,
                  buildMmuString(slots).c_str());
    return buf;
}

std::string Server::buildDisassemblyLine(uint16_t addr, const std::vector<uint8_t>& slots)
{
    uint8_t len = 0;
    std::string mnemonic = m_debug->disassembleInstruction(addr, &len);
    if (mnemonic.empty())
        mnemonic = "?";

    // 7-char prefix "%04X %X " (address, zone digit) + uppercased mnemonic:
    // DeZog slices the opcode via substring(7, 7+4)
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%04X %X ", addr,
                  zoneDigitForAddr(addr, slots, isUnbankedMachine(m_debug->getMachineType())));
    return std::string(buf) + toUpperAscii(mnemonic);
}

bool Server::sendStepOutput(int sock)
{
    // remote_get_regs_disassemble with debug settings bit 0: optional
    // registers line (with TSTATES suffix) + one disassembly line at PC
    if (m_debugSettings & 1)
    {
        if (!sendLine(sock, buildRegistersLine(m_debug->getRegisters(), m_debug->getSlots()) +
                                " TSTATES: 0"))
            return false;
    }
    const uint16_t pc = m_debug->getRegisters().pc;
    return sendLine(sock, buildDisassemblyLine(pc, m_debug->getSlots()));
}

/// endregion </Wire formatting>

/// region <Execution>

// Consumes the client line that interrupted the run (DeZog pauses by sending
// a bare newline). Anything else is logged and discarded.
void drainInterruptLine(int sock)
{
    char buf[256];
    while (true)
    {
        const ssize_t n = recv(sock, buf, sizeof(buf), 0);
        if (n <= 0)
            return;
        if (std::memchr(buf, '\n', static_cast<size_t>(n)) != nullptr)
            return;
    }
}

void Server::runUntilStop(int sock, bool reportStop)
{
    while (!m_stopRequested.load())
    {
        // Clear the stop flag BEFORE resuming so a breakpoint that fires
        // immediately cannot be missed (lost-stop race)
        {
            std::lock_guard<std::mutex> lock(m_runMutex);
            m_runStopFlag = false;
            m_runReason = dzrp::BreakReason::NONE;
            m_runAddr = 0;
        }
        m_debug->resume();

        bool interrupted = false;
        while (true)
        {
            if (m_stopRequested.load())
                return;
            {
                std::unique_lock<std::mutex> lock(m_runMutex);
                m_runCv.wait_for(lock, std::chrono::milliseconds(5),
                                 [this] { return m_runStopFlag; });
                if (m_runStopFlag)
                    break;
            }
            // Client data interrupts the run (EOF counts as readable). The
            // pause blocks until the Z80 thread parks and notifies MANUAL.
            if (!interrupted && waitForSocketRead(sock, 0) > 0)
            {
                interrupted = true;
                drainInterruptLine(sock);
                m_debug->pause();
            }
        }

        dzrp::BreakReason reason;
        uint16_t addr;
        {
            std::lock_guard<std::mutex> lock(m_runMutex);
            reason = m_runReason;
            addr = m_runAddr;
        }

        bool known = false;
        BreakpointEntry* entry =
            reason == dzrp::BreakReason::BREAKPOINT ? stoppingBreakpointAt(addr, known) : nullptr;
        if (known && !entry)
            continue;  // condition false / pass count not reached: resume silently

        if (reason == dzrp::BreakReason::BREAKPOINT && reportStop)
        {
            // ZEsarUX echoes the breakpoint condition
            const std::string detail =
                entry && !entry->condition.empty() ? entry->condition : "PC=" + hex4Upper(addr) + "H";
            sendLine(sock, "Breakpoint fired: " + detail);
        }
        else if (reason == dzrp::BreakReason::WATCHPOINT_READ && reportStop)
        {
            sendLine(sock, "Breakpoint fired: Memory Breakpoint Read Address: " + hex4Upper(addr) + "H");
        }
        else if (reason == dzrp::BreakReason::WATCHPOINT_WRITE && reportStop)
        {
            sendLine(sock, "Breakpoint fired: Memory Breakpoint Write Address: " + hex4Upper(addr) + "H");
        }
        // MANUAL / OTHER: no "Breakpoint fired" line, just the step output
        break;
    }

    sendStepOutput(sock);
}

/// endregion </Execution>

/// region <Breakpoint management>

void Server::installBreakpoint(BreakpointEntry& entry)
{
    if (entry.adapterId || !entry.hasAddress)
        return;
    // The condition goes to the core too when it translates: the core then skips the false hits without stopping
    // the machine. Conditions and pass counts are still evaluated here on every stop (the reference)
    std::string coreCondition;
    std::string reason;
    if (!entry.conditionRest.empty() && !translateToCore(entry.conditionRest, coreCondition, reason))
        std::cout << "[ZRCP] Condition '" << entry.conditionRest << "' stays in the server (" << reason << ")\n";
    if (!coreCondition.empty())
    {
        entry.adapterId = m_debug->addBreakpoint(entry.addr, 0, coreCondition, false);
        if (!entry.adapterId)
            std::cout << "[ZRCP] The core refused condition '" << coreCondition << "': it stays in the server\n";
    }
    if (!entry.adapterId)
        entry.adapterId = m_debug->addBreakpoint(entry.addr, 0, "", false);
    if (!entry.adapterId)
        std::cout << "[ZRCP] Failed to install breakpoint at " << hex4Upper(entry.addr) << "h\n";
}

void Server::uninstallBreakpoint(BreakpointEntry& entry)
{
    if (entry.adapterId)
    {
        m_debug->removeBreakpoint(entry.adapterId);
        entry.adapterId = 0;
    }
}

Server::BreakpointEntry* Server::stoppingBreakpointAt(uint16_t addr, bool& known)
{
    // Every breakpoint at the address gets its condition and pass count checked (each counts its own hits): the
    // core stopped for one of them, which one it was is not reported
    known = false;
    BreakpointEntry* stopping = nullptr;
    for (auto& [id, entry] : m_breakpoints)
    {
        if (!entry.enabled || !entry.hasAddress || entry.addr != addr)
            continue;
        known = true;
        if (breakpointShouldStop(entry) && !stopping)
            stopping = &entry;
    }
    return stopping;
}

bool Server::breakpointShouldStop(BreakpointEntry& entry)
{
    bool stop = true;
    if (!entry.conditionRest.empty())
    {
        dzrp::IDebugInterface::Registers regs = m_debug->getRegisters();
        std::vector<uint8_t> slots = m_debug->getSlots();
        ConditionContext context;
        context.regs = &regs;
        context.slots = &slots;
        context.breakpointAddr = entry.addr;
        context.readMem = [this](uint16_t a) { return readMemByte(a); };

        std::string error;
        stop = ConditionEvaluator::evaluate(entry.conditionRest, context, &error);
        if (!error.empty())
        {
            // Parse failures stop conservatively (see zesaruxcondition.h)
            std::cout << "[ZRCP] Condition error ('" << entry.conditionRest << "'): " << error
                      << " - stopping\n";
        }
    }

    if (stop && entry.passCount > 0)
    {
        // ZEsarUX debug.c: a pass-counted breakpoint fires once, on the hit that reaches the count, never after
        if (entry.hitCount < entry.passCount)
            ++entry.hitCount;
        else
            entry.hitCount = entry.passCount + 1;  // past the count: stays there
        stop = entry.hitCount == entry.passCount;
    }
    return stop;
}

uint8_t Server::fallbackInstructionLength(uint16_t pc)
{
    // Only needed when the disassembler is unavailable and the opcode is a
    // CALL/RST (the only shapes DeZog's step-over produces)
    const uint8_t opcode = readMemByte(pc);
    if (opcode == 0xCD || (opcode & 0xC7) == 0xC4)
        return 3;  // CALL nn / CALL cc,nn
    return 1;      // RST p (and anything else)
}

bool Server::resolveConditionAddress(const std::string& condition, uint16_t& addrOut)
{
    // Both no-PC-literal shapes DeZog emits carry an "SP>=<decimal>" term.
    const std::string upper = toUpperAscii(trimString(condition));
    const size_t spPos = upper.find("SP>=");
    if (spPos == std::string::npos)
        return false;

    size_t numStart = spPos + 4;
    size_t numEnd = numStart;
    while (numEnd < upper.size() && std::isdigit(static_cast<unsigned char>(upper[numEnd])))
        ++numEnd;
    if (numEnd == numStart)
        return false;
    const uint16_t bpSp = static_cast<uint16_t>(
        std::strtoul(upper.substr(numStart, numEnd - numStart).c_str(), nullptr, 10));

    if (upper.compare(0, 4, "SP>=") == 0)
    {
        // Step-over: "SP>=<current SP>" - stop after the CALL/RST at PC
        // returns, i.e. at the instruction following it
        const uint16_t pc = m_debug->getRegisters().pc;
        uint8_t len = 0;
        m_debug->disassembleInstruction(pc, &len);
        if (len == 0)
            len = fallbackInstructionLength(pc);
        addrOut = static_cast<uint16_t>(pc + len);
        return true;
    }

    // Step-out: "PC=PEEKW(SP-2) AND SP>=<bpSp>" - the return address of the
    // frame popped at SP=bpSp is the word stored at bpSp-2
    addrOut = static_cast<uint16_t>(readMemByte(static_cast<uint16_t>(bpSp - 2)) |
                                    (readMemByte(static_cast<uint16_t>(bpSp - 1)) << 8));
    return true;
}

/// endregion </Breakpoint management>

/// region <Low-level I/O>

bool Server::sendRaw(int /*sock*/, const std::string& text)
{
    // Queued: sendPrompt sends the whole answer (every answer ends with a prompt)
    m_pending += text;
    return true;
}

bool Server::flushPending(int sock)
{
    const std::string text = std::move(m_pending);
    m_pending.clear();
    size_t sent = 0;
    while (sent < text.size())
    {
        const ssize_t n = send(sock, text.data() + sent, static_cast<SocketLength>(text.size() - sent), 0);
        if (n <= 0)
            return false;
        sent += static_cast<size_t>(n);
    }
    return true;
}

bool Server::sendLine(int sock, const std::string& line)
{
    m_answerHasData = true;
    return sendRaw(sock, line + "\n");
}

bool Server::sendPrompt(int sock)
{
    // DeZog (zesaruxsocket.ts receiveSocket) accepts a response only when the
    // chunk splits into >= 2 lines and the last one starts with "command" and
    // ends with "> ". "log> " lines are removed BEFORE that check, so an
    // answer that sent no data line needs an empty line of its own to keep the
    // prompt off split index 0 - otherwise DeZog times out ("did not answer in
    // time") on commands like close-all-menus or hard-reset-cpu.
    if (!m_answerHasData)
        sendRaw(sock, "\n");
    // No trailing newline, exactly like ZEsarUX; the answer and the prompt in one send()
    sendRaw(sock, PROMPT);
    return flushPending(sock);
}

void Server::sendLog(int sock, const std::string& text)
{
    // "log> " lines are forwarded to the DeZog output panel. Sent via sendRaw
    // on purpose: DeZog strips log lines BEFORE its prompt check, so they must
    // not mark the answer as having data - a log-only answer still needs the
    // leading empty line from sendPrompt.
    sendRaw(sock, "log> " + text + "\n");
}

uint8_t Server::readMemByte(uint16_t addr)
{
    const std::vector<uint8_t> data = m_debug->readMemory(addr, 1);
    return data.empty() ? 0 : data[0];
}

/// endregion </Low-level I/O>
}  // namespace zrcp
