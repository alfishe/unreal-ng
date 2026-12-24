#include "dzrpserver.h"

#include "dezogcondition.h"
#include "platform-sockets.h"
#include <cstring>
#include <iostream>

namespace dzrp {

Server::Server(IDebugInterface* debug, const ServerConfig& config)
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
        std::cerr << "[DZRP] Failed to create socket\n";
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
        std::cerr << "[DZRP] Failed to bind to port " << m_config.port << "\n";
        closeSocket(m_listenSocket);
        return false;
    }

    // Get actual port (useful if port was 0)
    socklen_t addrLen = sizeof(addr);
    getsockname(m_listenSocket, reinterpret_cast<sockaddr*>(&addr), &addrLen);
    m_actualPort = ntohs(addr.sin_port);

    if (listen(m_listenSocket, 1) < 0)
    {
        std::cerr << "[DZRP] Failed to listen\n";
        closeSocket(m_listenSocket);
        return false;
    }

    m_running.store(true);
    m_stopRequested.store(false);
    m_acceptThread = std::thread(&Server::acceptLoop, this);

    std::cout << "[DZRP] Server listening on " << m_config.bindAddress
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
    // (close waits for the syscall's fd reference) - observed as a 30+ minute
    // hang in AutomationDezog_test.StartFailsWhenPortBusy under load.
    if (m_acceptThread.joinable())
        m_acceptThread.join();

    // Safe now: no thread is using the sockets anymore.
    if (m_listenSocket != INVALID_SOCKET)
    {
        closeSocket(m_listenSocket);
        m_listenSocket = INVALID_SOCKET;
    }

    // Close client socket
    {
        std::lock_guard<std::mutex> lock(m_sessionMutex);
        if (m_clientSocket != INVALID_SOCKET)
        {
            closeSocket(m_clientSocket);
            m_clientSocket = INVALID_SOCKET;
        }
    }

    m_running.store(false);
    cleanupSockets();

    std::cout << "[DZRP] Server stopped\n";
}

void Server::acceptLoop()
{
    while (!m_stopRequested.load())
    {
        sockaddr_in clientAddr{};
        socklen_t clientLen = sizeof(clientAddr);

        // Poll with a timeout instead of a blocking accept(): Server::stop()
        // joins this thread BEFORE closing the listen socket, so the loop must
        // wake on the stop flag within one poll quantum (a plain accept() would
        // sleep until a client connects and stall stop() for its full join).
        int ready = waitForSocketRead(m_listenSocket, 100);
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
        std::cout << "[DZRP] Client connected from " << clientIp << "\n";
        m_debug->onClientConnected(PeerAddressOf(clientSock));

        {
            std::lock_guard<std::mutex> lock(m_sessionMutex);
            m_clientSocket = clientSock;
        }

        sessionLoop(clientSock);

        {
            std::lock_guard<std::mutex> lock(m_sessionMutex);
            if (m_clientSocket == clientSock)
            {
                closeSocket(m_clientSocket);
                m_clientSocket = INVALID_SOCKET;
            }
        }

        m_postResponseAction = nullptr;
        m_breakpoints.clear();
        m_debug->onSessionClosed();

        std::cout << "[DZRP] Client disconnected\n";
    }
}

void Server::sessionLoop(SOCKET clientSocket)
{
    std::vector<uint8_t> recvBuffer;
    recvBuffer.reserve(65536);

    uint8_t tempBuf[4096];

    while (!m_stopRequested.load())
    {
        // Wait for data with timeout
        int pollResult = waitForSocketRead(clientSocket, 100);
        if (pollResult < 0)
            break;
        if (m_debug->controlTakenBack())
        {
            tellControlTakenBack();
            return;
        }
        if (pollResult == 0)
            continue;

        ssize_t bytesRead = recv(clientSocket, reinterpret_cast<char*>(tempBuf),
                                  sizeof(tempBuf), 0);
        if (bytesRead <= 0)
            break;

        recvBuffer.insert(recvBuffer.end(), tempBuf, tempBuf + bytesRead);

        // Process complete messages
        while (recvBuffer.size() >= 4)
        {
            std::vector<uint8_t> payload;
            size_t consumed = Protocol::readFramedMessage(
                recvBuffer.data(), recvBuffer.size(), payload);

            if (consumed == 0)
                break;

            // Parse and handle command
            auto cmdOpt = Protocol::parseCommand(payload.data(), payload.size());
            if (cmdOpt)
            {
                m_postResponseAction = nullptr;
                Response resp = handleCommand(*cmdOpt);
                auto respData = Protocol::serializeResponse(resp);

                if (!sendAll(clientSocket, respData))
                    return;

                // Deferred side effects (e.g. pause → NTF_PAUSE) run only after the ACK is on the wire
                if (m_postResponseAction)
                {
                    auto action = std::move(m_postResponseAction);
                    m_postResponseAction = nullptr;
                    action();
                }
            }

            recvBuffer.erase(recvBuffer.begin(), recvBuffer.begin() + consumed);
        }
    }
}

namespace
{
// One-line trace per command. The stall diagnosis story: DeZog serializes its
// command queue (dzrpbufferremote.ts receivedMsg), so a single unanswered
// command freezes the whole session with no client-side hint. These logs make
// the last-received command visible in the host console.
const char* commandName(CommandId id)
{
    using CI = CommandId;
    switch (id)
    {
        case CI::CMD_INIT: return "INIT";
        case CI::CMD_CLOSE: return "CLOSE";
        case CI::CMD_GET_REGISTERS: return "GET_REGISTERS";
        case CI::CMD_SET_REGISTER: return "SET_REGISTER";
        case CI::CMD_WRITE_BANK: return "WRITE_BANK";
        case CI::CMD_CONTINUE: return "CONTINUE";
        case CI::CMD_PAUSE: return "PAUSE";
        case CI::CMD_READ_MEM: return "READ_MEM";
        case CI::CMD_WRITE_MEM: return "WRITE_MEM";
        case CI::CMD_SET_SLOT: return "SET_SLOT";
        case CI::CMD_GET_TBBLUE_REG: return "GET_TBBLUE_REG";
        case CI::CMD_READ_BANK_MEM: return "READ_BANK_MEM";
        case CI::CMD_WRITE_BANK_MEM: return "WRITE_BANK_MEM";
        case CI::CMD_SET_NEXTREGS: return "SET_NEXTREGS";
        case CI::CMD_READ_MEM_BLOCKS: return "READ_MEM_BLOCKS";
        case CI::CMD_GET_SPRITES_PALETTE: return "GET_SPRITES_PALETTE";
        case CI::CMD_GET_SPRITES_CLIP_WINDOW_AND_CONTROL: return "GET_SPRITES_CLIP_WINDOW_AND_CONTROL";
        case CI::CMD_GET_SPRITES: return "GET_SPRITES";
        case CI::CMD_GET_SPRITE_PATTERNS: return "GET_SPRITE_PATTERNS";
        case CI::CMD_SET_BORDER: return "SET_BORDER";
        case CI::CMD_READ_PORT: return "READ_PORT";
        case CI::CMD_WRITE_PORT: return "WRITE_PORT";
        case CI::CMD_INTERRUPT_ON_OFF: return "INTERRUPT_ON_OFF";
        case CI::CMD_EXEC_ASM: return "EXEC_ASM";
        case CI::CMD_ADD_BREAKPOINT: return "ADD_BREAKPOINT";
        case CI::CMD_REMOVE_BREAKPOINT: return "REMOVE_BREAKPOINT";
        case CI::CMD_ADD_WATCHPOINT: return "ADD_WATCHPOINT";
        case CI::CMD_REMOVE_WATCHPOINT: return "REMOVE_WATCHPOINT";
        case CI::CMD_READ_STATE: return "READ_STATE";
        case CI::CMD_WRITE_STATE: return "WRITE_STATE";
        case CI::CMD_GET_HISTORY_INFO: return "GET_HISTORY_INFO";
        case CI::CMD_GET_HISTORY_ENTRY: return "GET_HISTORY_ENTRY";
        default: return nullptr;
    }
}

void logCommand(const Command& cmd)
{
    const char* name = commandName(cmd.cmdId);
    if (name)
        std::cout << "[DZRP] cmd " << name << " seq=" << static_cast<int>(cmd.seqNo) << "\n";
    else
        std::cout << "[DZRP] cmd 0x" << std::hex << static_cast<int>(cmd.cmdId) << std::dec
                  << " (unknown) seq=" << static_cast<int>(cmd.seqNo) << "\n";
}
}  // namespace

Response Server::handleCommand(const Command& cmd)
{
    logCommand(cmd);

    switch (cmd.cmdId)
    {
        case CommandId::CMD_INIT:
            return handleInit(cmd);
        case CommandId::CMD_CLOSE:
            return handleClose(cmd);
        case CommandId::CMD_GET_REGISTERS:
            return handleGetRegisters(cmd);
        case CommandId::CMD_SET_REGISTER:
            return handleSetRegister(cmd);
        case CommandId::CMD_CONTINUE:
            return handleContinue(cmd);
        case CommandId::CMD_PAUSE:
            return handlePause(cmd);
        case CommandId::CMD_READ_MEM:
            return handleReadMem(cmd);
        case CommandId::CMD_WRITE_MEM:
            return handleWriteMem(cmd);
        case CommandId::CMD_ADD_BREAKPOINT:
            return handleAddBreakpoint(cmd);
        case CommandId::CMD_REMOVE_BREAKPOINT:
            return handleRemoveBreakpoint(cmd);
        case CommandId::CMD_ADD_WATCHPOINT:
            return handleAddWatchpoint(cmd);
        case CommandId::CMD_REMOVE_WATCHPOINT:
            return handleRemoveWatchpoint(cmd);
        case CommandId::CMD_GET_SUPPORTED_COMMANDS:
            return handleGetSupportedCommands(cmd);
        case CommandId::CMD_SET_SLOT:
            return handleSetSlot(cmd);
        case CommandId::CMD_WRITE_BANK:
            return handleWriteBank(cmd);
        case CommandId::CMD_READ_BANK_MEM:
            return handleReadBankMem(cmd);
        case CommandId::CMD_WRITE_BANK_MEM:
            return handleWriteBankMem(cmd);
        case CommandId::CMD_SET_NEXTREGS:
            return handleSetNextRegs(cmd);
        case CommandId::CMD_GET_TBBLUE_REG:
            return handleGetTbblueReg(cmd);
        case CommandId::CMD_READ_MEM_BLOCKS:
            return handleReadMemBlocks(cmd);
        case CommandId::CMD_GET_SPRITES_PALETTE:
            return handleGetSpritesPalette(cmd);
        case CommandId::CMD_GET_SPRITES_CLIP_WINDOW_AND_CONTROL:
            return handleGetSpritesClip(cmd);
        case CommandId::CMD_GET_SPRITES:
            return handleGetSprites(cmd);
        case CommandId::CMD_GET_SPRITE_PATTERNS:
            return handleGetSpritePatterns(cmd);
        case CommandId::CMD_SET_BORDER:
            return handleSetBorder(cmd);
        case CommandId::CMD_READ_PORT:
            return handleReadPort(cmd);
        case CommandId::CMD_WRITE_PORT:
            return handleWritePort(cmd);
        case CommandId::CMD_READ_STATE:
            return handleReadState(cmd);
        case CommandId::CMD_WRITE_STATE:
            return handleWriteState(cmd);
        case CommandId::CMD_GET_HISTORY_INFO:
            return handleGetHistoryInfo(cmd);
        case CommandId::CMD_GET_HISTORY_ENTRY:
            return handleGetHistoryEntry(cmd);
        case CommandId::CMD_SET_BREAKPOINTS:
            return handleSetBreakpoints(cmd);
        case CommandId::CMD_RESTORE_MEM:
            return handleRestoreMem(cmd);
        case CommandId::CMD_LOOPBACK:
            return handleLoopback(cmd);
        case CommandId::CMD_EXEC_ASM:
            return handleExecAsm(cmd);
        case CommandId::CMD_INTERRUPT_ON_OFF:
            return handleInterruptOnOff(cmd);
        default:
            return makeNak(cmd.seqNo);
    }
}

Response Server::makeNak(uint8_t seqNo)
{
    // NOTE: DeZog client doesn't handle NAK bit (compares seq bytes raw).
    // Return empty ACK instead to avoid session-fatal "wrong SeqNo" error.
    // Keep NAK code path dormant until DeZog implements NAK receiving.
    Response resp;
    resp.seqNo = seqNo;
    resp.nak = false;  // Empty ACK, not NAK
    std::cerr << "[DZRP] Unknown command, returning empty ACK\n";
    return resp;
}

bool Server::sendAll(SOCKET socket, const std::vector<uint8_t>& data)
{
    std::lock_guard<std::mutex> lock(m_sessionMutex);

    size_t totalSent = 0;
    while (totalSent < data.size())
    {
        ssize_t sent = send(socket,
                            reinterpret_cast<const char*>(data.data() + totalSent),
                            static_cast<SocketLength>(data.size() - totalSent), 0);
        if (sent <= 0)
            return false;
        totalSent += static_cast<size_t>(sent);
    }
    return true;
}

Response Server::handleInit(const Command& cmd)
{
    Response resp;
    resp.seqNo = cmd.seqNo;

    // Parse client version and name from payload
    // payload: version(3) + name(nul-terminated)

    // DeZog can connect while the host UI is still creating the emulator
    // (observed with unreal-qt: DZRP server listens before the GUI emulator
    // exists). Waiting briefly keeps INIT answering with a real machine type;
    // otherwise DeZog aborts with "Unknown machine type 0 received" or, worse,
    // attaches to nothing and every later command silently returns defaults.
    if (!m_debug->waitForTarget(m_config.targetWaitMs))
    {
        // error(1), no version/machine/name: DeZog reports
        // "Remote returned an error code: 1" and ends the session cleanly.
        resp.payload.push_back(1);
        std::cerr << "[DZRP] CMD_INIT - no emulator target, returning error\n";
        return resp;
    }

    // Build response: error(1) + version(3) + machine(1) + name(nul)
    resp.payload.push_back(0);  // No error

    resp.payload.push_back(VERSION_MAJOR);
    resp.payload.push_back(VERSION_MINOR);
    resp.payload.push_back(VERSION_PATCH);

    resp.payload.push_back(static_cast<uint8_t>(m_debug->getMachineType()));

    std::string fullName = m_config.serverName + " v" + m_config.serverVersion;
    Protocol::writeNulString(resp.payload, fullName);

    m_debug->onSessionOpened();

    std::cout << "[DZRP] CMD_INIT - handshake complete\n";
    return resp;
}

Response Server::handleClose(const Command& cmd)
{
    Response resp;
    resp.seqNo = cmd.seqNo;
    std::cout << "[DZRP] CMD_CLOSE - session ending\n";
    return resp;
}

Response Server::handleGetRegisters(const Command& cmd)
{
    Response resp;
    resp.seqNo = cmd.seqNo;

    appendRegisters(resp.payload, m_debug->getRegisters(), m_debug->getSlots());
    return resp;
}

void Server::appendRegisters(std::vector<uint8_t>& out, const IDebugInterface::Registers& regs,
                             const std::vector<uint8_t>& slots)
{
    // 29-byte register block (pc..reserved + nslots count at index 28) followed
    // by `nslots` slot bytes at index 29. No trailing padding: a caller (history)
    // may append more fields immediately after the slots.
    size_t base = out.size();
    out.resize(base + 29 + slots.size());

    uint8_t* p = out.data() + base;
    Protocol::writeU16LE(p + 0, regs.pc);
    Protocol::writeU16LE(p + 2, regs.sp);
    Protocol::writeU16LE(p + 4, regs.af);
    Protocol::writeU16LE(p + 6, regs.bc);
    Protocol::writeU16LE(p + 8, regs.de);
    Protocol::writeU16LE(p + 10, regs.hl);
    Protocol::writeU16LE(p + 12, regs.ix);
    Protocol::writeU16LE(p + 14, regs.iy);
    Protocol::writeU16LE(p + 16, regs.af2);
    Protocol::writeU16LE(p + 18, regs.bc2);
    Protocol::writeU16LE(p + 20, regs.de2);
    Protocol::writeU16LE(p + 22, regs.hl2);
    p[24] = regs.r;
    p[25] = regs.i;
    p[26] = regs.im;
    p[27] = 0;  // reserved
    p[28] = static_cast<uint8_t>(slots.size());

    for (size_t i = 0; i < slots.size(); ++i)
    {
        p[29 + i] = slots[i];
    }
}

Response Server::handleGetHistoryInfo(const Command& cmd)
{
    Response resp;
    resp.seqNo = cmd.seqNo;
    resp.payload = {static_cast<uint8_t>(m_debug->isHistoryAvailable() ? 1 : 0),
                    static_cast<uint8_t>(m_debug->isHistoryRecording() ? 1 : 0), 0, 0};
    return resp;
}

Response Server::handleGetHistoryEntry(const Command& cmd)
{
    Response resp;
    resp.seqNo = cmd.seqNo;

    if (!m_debug->isHistoryAvailable())
    {
        resp.payload.push_back(static_cast<uint8_t>(HistoryError::NOT_AVAILABLE));
        return resp;
    }

    if (cmd.payload.size() < 4)
    {
        resp.payload.push_back(static_cast<uint8_t>(HistoryError::OUT_OF_RANGE));
        return resp;
    }

    uint32_t index = Protocol::readU32LE(cmd.payload.data());
    auto entry = m_debug->getHistoryEntry(index);
    if (!entry)
    {
        resp.payload.push_back(static_cast<uint8_t>(HistoryError::OUT_OF_RANGE));
        return resp;
    }

    resp.payload.push_back(static_cast<uint8_t>(HistoryError::OK));
    appendRegisters(resp.payload, entry->regs, entry->slots);
    resp.payload.insert(resp.payload.end(), entry->opcodes, entry->opcodes + 4);
    size_t spOffset = resp.payload.size();
    resp.payload.resize(spOffset + 2);
    Protocol::writeU16LE(resp.payload.data() + spOffset, entry->spContent);
    return resp;
}

Response Server::handleSetRegister(const Command& cmd)
{
    Response resp;
    resp.seqNo = cmd.seqNo;

    if (cmd.payload.size() >= 3)
    {
        auto regId = static_cast<RegisterId>(cmd.payload[0]);
        uint16_t value = Protocol::readU16LE(cmd.payload.data() + 1);
        m_debug->setRegister(regId, value);
    }

    return resp;
}

Response Server::handleContinue(const Command& cmd)
{
    Response resp;
    resp.seqNo = cmd.seqNo;

    // Clear any previous temp breakpoints via the debug interface
    m_debug->clearTemporaryBreakpoints();

    // payload: bp1_enable(1) + bp1_addr(2) + bp2_enable(1) + bp2_addr(2) +
    //          alternate(1) + range_start(2) + range_end(2)
    if (cmd.payload.size() >= 11)
    {
        bool bp1Enable = cmd.payload[0] != 0;
        uint16_t bp1Addr = Protocol::readU16LE(cmd.payload.data() + 1);
        bool bp2Enable = cmd.payload[3] != 0;
        uint16_t bp2Addr = Protocol::readU16LE(cmd.payload.data() + 4);
        // uint8_t alternate = cmd.payload[6];  // 0=none, 1=step-over, 2=step-out (not impl)

        // Set temporary breakpoints for step-into/step-over (marked temporary=true)
        if (bp1Enable)
        {
            uint16_t id = m_debug->addBreakpoint(bp1Addr, 0, "", true);
            if (id == 0)
                std::cerr << "[DZRP] Failed to set temp BP at 0x" << std::hex << bp1Addr << std::dec << "\n";
        }
        if (bp2Enable)
        {
            uint16_t id = m_debug->addBreakpoint(bp2Addr, 0, "", true);
            if (id == 0)
                std::cerr << "[DZRP] Failed to set temp BP at 0x" << std::hex << bp2Addr << std::dec << "\n";
        }
    }

    m_debug->resume();

    return resp;
}

Response Server::handlePause(const Command& cmd)
{
    Response resp;
    resp.seqNo = cmd.seqNo;

    // The debug interface emits NTF_PAUSE synchronously from pause(); defer it
    // until the ACK has been sent so the wire order is always ACK → NTF_PAUSE.
    m_postResponseAction = [this]() { m_debug->pause(); };

    return resp;
}

Response Server::handleReadMem(const Command& cmd)
{
    Response resp;
    resp.seqNo = cmd.seqNo;

    if (cmd.payload.size() >= 5)
    {
        // reserved(1) + addr(2) + size(2)
        uint16_t addr = Protocol::readU16LE(cmd.payload.data() + 1);
        uint16_t size = Protocol::readU16LE(cmd.payload.data() + 3);

        resp.payload = m_debug->readMemory(addr, size);
    }

    return resp;
}

Response Server::handleWriteMem(const Command& cmd)
{
    Response resp;
    resp.seqNo = cmd.seqNo;

    if (cmd.payload.size() >= 3)
    {
        // reserved(1) + addr(2) + data...
        uint16_t addr = Protocol::readU16LE(cmd.payload.data() + 1);
        std::vector<uint8_t> data(cmd.payload.begin() + 3, cmd.payload.end());
        m_debug->writeMemory(addr, data);
    }

    return resp;
}

Response Server::handleAddBreakpoint(const Command& cmd)
{
    Response resp;
    resp.seqNo = cmd.seqNo;

    uint16_t bpId = 0;

    if (cmd.payload.size() >= 4)
    {
        // addr(2) + bank(1) + condition(nul-terminated)
        uint16_t addr = Protocol::readU16LE(cmd.payload.data());
        uint8_t bank = cmd.payload[2];
        std::string condition = Protocol::readNulString(
            cmd.payload.data() + 3, cmd.payload.size() - 3);

        // DeZog checks the condition on every pause anyway; the core form only spares the pauses where it is
        // false. What does not translate is set without a condition (DeZog alone decides)
        std::string coreCondition;
        std::string reason;
        if (!condition.empty() && !translateCondition(condition, coreCondition, reason))
            std::cout << "[DZRP] Condition '" << condition << "' is checked by DeZog only (" << reason << ")\n";
        if (!coreCondition.empty())
            bpId = m_debug->addBreakpoint(addr, bank, coreCondition);
        if (!bpId)
            bpId = m_debug->addBreakpoint(addr, bank, "");
        m_breakpoints[bpId] = addr;
    }

    resp.payload.resize(2);
    Protocol::writeU16LE(resp.payload.data(), bpId);

    return resp;
}

Response Server::handleRemoveBreakpoint(const Command& cmd)
{
    Response resp;
    resp.seqNo = cmd.seqNo;

    if (cmd.payload.size() >= 2)
    {
        uint16_t bpId = Protocol::readU16LE(cmd.payload.data());
        m_debug->removeBreakpoint(bpId);
        m_breakpoints.erase(bpId);
    }

    return resp;
}

Response Server::handleAddWatchpoint(const Command& cmd)
{
    Response resp;
    resp.seqNo = cmd.seqNo;

    uint8_t error = 1;  // Default error

    if (cmd.payload.size() >= 6)
    {
        // addr(2) + bank(1) + size(2) + access(1)
        uint16_t addr = Protocol::readU16LE(cmd.payload.data());
        uint8_t bank = cmd.payload[2];
        uint16_t size = Protocol::readU16LE(cmd.payload.data() + 3);
        auto access = static_cast<WatchAccess>(cmd.payload[5]);

        if (m_debug->addWatchpoint(addr, bank, size, access))
            error = 0;
    }

    resp.payload.push_back(error);
    return resp;
}

Response Server::handleRemoveWatchpoint(const Command& cmd)
{
    Response resp;
    resp.seqNo = cmd.seqNo;

    if (cmd.payload.size() >= 6)
    {
        uint16_t addr = Protocol::readU16LE(cmd.payload.data());
        uint8_t bank = cmd.payload[2];
        uint16_t size = Protocol::readU16LE(cmd.payload.data() + 3);
        auto access = static_cast<WatchAccess>(cmd.payload[5]);

        m_debug->removeWatchpoint(addr, bank, size, access);
    }

    return resp;
}

Response Server::handleGetSupportedCommands(const Command& cmd)
{
    Response resp;
    resp.seqNo = cmd.seqNo;
    resp.payload = Protocol::buildSupportedCommandsBitfield(m_debug->getMachineType() == MachineType::ZXNEXT);
    return resp;
}

Response Server::handleSetSlot(const Command& cmd)
{
    Response resp;
    resp.seqNo = cmd.seqNo;

    uint8_t error = 0;

    if (cmd.payload.size() >= 2)
    {
        uint8_t slot = cmd.payload[0];
        uint8_t bank = cmd.payload[1];
        m_debug->setSlot(slot, bank);
    }

    resp.payload.push_back(error);
    return resp;
}

Response Server::handleWriteBank(const Command& cmd)
{
    Response resp;
    resp.seqNo = cmd.seqNo;

    if (cmd.payload.size() >= 2)
    {
        uint8_t bank = cmd.payload[0];
        std::vector<uint8_t> data(cmd.payload.begin() + 1, cmd.payload.end());
        m_debug->writeBank(bank, data);
    }

    // error(1) + message(nul)
    resp.payload.push_back(0);  // No error
    resp.payload.push_back(0);  // Empty message

    return resp;
}

/// CMD_READ_BANK_MEM: bank(1) + offset(2) + size(2) -> the bytes (a Next 8K bank; the offset wraps inside it)
Response Server::handleReadBankMem(const Command& cmd)
{
    Response resp;
    resp.seqNo = cmd.seqNo;
    if (cmd.payload.size() >= 5)
    {
        const uint16_t offset = Protocol::readU16LE(cmd.payload.data() + 1);
        const uint16_t size = Protocol::readU16LE(cmd.payload.data() + 3);
        resp.payload = m_debug->readBankMemory(cmd.payload[0], offset, size);
    }
    return resp;
}

/// CMD_WRITE_BANK_MEM: bank(1) + offset(2) + data... -> empty
Response Server::handleWriteBankMem(const Command& cmd)
{
    Response resp;
    resp.seqNo = cmd.seqNo;
    if (cmd.payload.size() >= 3)
    {
        const uint16_t offset = Protocol::readU16LE(cmd.payload.data() + 1);
        std::vector<uint8_t> data(cmd.payload.begin() + 3, cmd.payload.end());
        m_debug->writeBankMemory(cmd.payload[0], offset, data);
    }
    return resp;
}

/// CMD_SET_NEXTREGS: (register, value) pairs, in order -> empty
Response Server::handleSetNextRegs(const Command& cmd)
{
    Response resp;
    resp.seqNo = cmd.seqNo;
    for (size_t i = 0; i + 1 < cmd.payload.size(); i += 2)
        m_debug->writeNextReg(cmd.payload[i], cmd.payload[i + 1]);
    return resp;
}

/// CMD_GET_TBBLUE_REG: register(1) -> value(1)
Response Server::handleGetTbblueReg(const Command& cmd)
{
    Response resp;
    resp.seqNo = cmd.seqNo;
    resp.payload.push_back(cmd.payload.empty() ? 0 : m_debug->readNextReg(cmd.payload[0]));
    return resp;
}

/// CMD_READ_MEM_BLOCKS: length(4, unused) + { addr(2) + size(2) }... -> the blocks one after the other (the 64K address space)
Response Server::handleReadMemBlocks(const Command& cmd)
{
    constexpr size_t kLengthField = 4;
    constexpr size_t kBlockEntry = 4;
    Response resp;
    resp.seqNo = cmd.seqNo;
    for (size_t i = kLengthField; i + kBlockEntry <= cmd.payload.size(); i += kBlockEntry)
    {
        const uint16_t addr = Protocol::readU16LE(cmd.payload.data() + i);
        const uint16_t size = Protocol::readU16LE(cmd.payload.data() + i + 2);
        const std::vector<uint8_t> block = m_debug->readMemory(addr, size);
        resp.payload.insert(resp.payload.end(), block.begin(), block.end());
    }
    return resp;
}

/// CMD_GET_SPRITES_PALETTE: palette(1, 0 / 1) -> 256 x (colour, 9th-bit byte)
Response Server::handleGetSpritesPalette(const Command& cmd)
{
    Response resp;
    resp.seqNo = cmd.seqNo;
    resp.payload = m_debug->getSpritesPalette(cmd.payload.empty() ? 0 : (cmd.payload[0] & 1));
    return resp;
}

/// CMD_GET_SPRITES_CLIP_WINDOW_AND_CONTROL: -> xl, xr, yt, yb, NR #15
Response Server::handleGetSpritesClip(const Command& cmd)
{
    Response resp;
    resp.seqNo = cmd.seqNo;
    resp.payload = m_debug->getSpritesClipWindowAndControl();
    return resp;
}

/// CMD_GET_SPRITES: index(1) + count(1) -> count x 5 attribute bytes
Response Server::handleGetSprites(const Command& cmd)
{
    Response resp;
    resp.seqNo = cmd.seqNo;
    if (cmd.payload.size() >= 2)
        resp.payload = m_debug->getSprites(cmd.payload[0], cmd.payload[1]);
    return resp;
}

/// CMD_GET_SPRITE_PATTERNS: index(1) + count(1) -> count x 256 pattern bytes
Response Server::handleGetSpritePatterns(const Command& cmd)
{
    Response resp;
    resp.seqNo = cmd.seqNo;
    if (cmd.payload.size() >= 2)
        resp.payload = m_debug->getSpritePatterns(cmd.payload[0], cmd.payload[1]);
    return resp;
}

Response Server::handleSetBorder(const Command& cmd)
{
    Response resp;
    resp.seqNo = cmd.seqNo;

    if (cmd.payload.size() >= 1)
    {
        uint8_t color = cmd.payload[0] & 0x07;
        m_debug->setBorder(color);
    }

    return resp;
}

Response Server::handleReadPort(const Command& cmd)
{
    // DeZog (cspectremote.ts sendDzrpCmdReadPort): payload = port(2),
    // response = exactly one data byte (data[0] is the value).
    Response resp;
    resp.seqNo = cmd.seqNo;

    if (cmd.payload.size() >= 2)
    {
        uint16_t port = Protocol::readU16LE(cmd.payload.data());
        resp.payload.push_back(m_debug->readPort(port));
    }

    return resp;
}

Response Server::handleWritePort(const Command& cmd)
{
    // DeZog (cspectremote.ts sendDzrpCmdWritePort): payload = port(2) + value(1),
    // response = empty.
    Response resp;
    resp.seqNo = cmd.seqNo;

    if (cmd.payload.size() >= 3)
    {
        uint16_t port = Protocol::readU16LE(cmd.payload.data());
        m_debug->writePort(port, cmd.payload[2]);
    }

    return resp;
}

Response Server::handleReadState(const Command& cmd)
{
    Response resp;
    resp.seqNo = cmd.seqNo;
    resp.payload = m_debug->captureState();
    return resp;
}

Response Server::handleWriteState(const Command& cmd)
{
    Response resp;
    resp.seqNo = cmd.seqNo;

    if (!cmd.payload.empty())
    {
        m_debug->restoreState(cmd.payload);
    }

    return resp;
}

void Server::tellControlTakenBack()
{
    const IDebugInterface::Registers regs = m_debug->getRegisters();
    notifyPause(
        BreakReason::OTHER, regs.pc, 0,
        "revoked_by_user: the user took control back (at the GUI or from a companion); this debug session has ended. "
        "Do not reconnect without asking the user.");
    std::cout << "[DZRP] The user took control back: closing the session\n";
}

void Server::notifyPause(BreakReason reason, uint16_t addr, uint8_t bank,
                         const std::string& message)
{
    // Clear temporary breakpoints on pause
    m_debug->clearTemporaryBreakpoints();

    std::lock_guard<std::mutex> lock(m_sessionMutex);
    if (m_clientSocket == INVALID_SOCKET)
        return;

    Notification notif;
    notif.notifyId = NotificationId::NTF_PAUSE;

    // reason(1) + addr(2) + bank(1) + message(nul)
    notif.payload.push_back(static_cast<uint8_t>(reason));

    size_t addrOffset = notif.payload.size();
    notif.payload.resize(addrOffset + 2);
    Protocol::writeU16LE(notif.payload.data() + addrOffset, addr);

    notif.payload.push_back(bank);

    Protocol::writeNulString(notif.payload, message);

    auto data = Protocol::serializeNotification(notif);

    // Send all bytes
    size_t totalSent = 0;
    while (totalSent < data.size())
    {
        ssize_t sent = send(m_clientSocket,
                            reinterpret_cast<const char*>(data.data() + totalSent),
                            static_cast<SocketLength>(data.size() - totalSent), 0);
        if (sent <= 0)
            return;
        totalSent += static_cast<size_t>(sent);
    }
}

/// CMD_SET_BREAKPOINTS: long addresses (3 bytes each) -> the byte at each. dezogif patches an RST there and answers
/// the byte it replaced; the breakpoints here are the emulator's own, so nothing is patched and the byte is the
/// memory's (dzrpbufferremote.ts sendDzrpCmdSetBreakpoints)
Response Server::handleSetBreakpoints(const Command& cmd)
{
    Response resp;
    resp.seqNo = cmd.seqNo;
    for (size_t i = 0; i + 3 <= cmd.payload.size(); i += 3)
    {
        const uint16_t addr = Protocol::readU16LE(cmd.payload.data() + i);
        const std::vector<uint8_t> byte = m_debug->readMemory(addr, 1);
        resp.payload.push_back(byte.empty() ? 0 : byte[0]);
    }
    return resp;
}

/// CMD_RESTORE_MEM: puts back the bytes CMD_SET_BREAKPOINTS replaced. Nothing was replaced (see above): writing the
/// bytes back would undo what the program wrote there since, so an empty ACK
Response Server::handleRestoreMem(const Command& cmd)
{
    Response resp;
    resp.seqNo = cmd.seqNo;
    return resp;
}

/// CMD_LOOPBACK: the payload back (a transport test)
Response Server::handleLoopback(const Command& cmd)
{
    Response resp;
    resp.seqNo = cmd.seqNo;
    resp.payload = cmd.payload;
    return resp;
}

/// CMD_EXEC_ASM: error(1) + F A C B E D L H. Running code sent by the debugger is not supported: error 1, zeros
Response Server::handleExecAsm(const Command& cmd)
{
    Response resp;
    resp.seqNo = cmd.seqNo;
    resp.payload.assign(9, 0);
    resp.payload[0] = 1;
    return resp;
}

/// CMD_INTERRUPT_ON_OFF: on(1) -> an empty ACK
Response Server::handleInterruptOnOff(const Command& cmd)
{
    Response resp;
    resp.seqNo = cmd.seqNo;
    if (!cmd.payload.empty())
        m_debug->setInterrupts(cmd.payload[0] != 0);
    return resp;
}

} // namespace dzrp
