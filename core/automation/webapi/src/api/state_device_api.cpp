/// Device state endpoints backed by the core DeviceState reports
/// (core/src/emulator/state/devicestate.h): TurboSound FM (2 x YM2203) and
/// the Beta Disk WD1793. The AY endpoints live in state_audio_api.cpp and
/// use the same reports. Every interface (Python, Lua, CLI, MCP) renders
/// the same trees, so the JSON here is the reference shape.

#include <drogon/HttpResponse.h>
#include <emulator/emulator.h>
#include <emulator/emulatormanager.h>
#include <emulator/io/rtc/ds12887.h>
#include <emulator/io/rtc/rtcaccess.h>
#include <emulator/io/sprinter/isa/isaaccess.h>
#include <emulator/io/network/traffic/trafficaccess.h>
#include <emulator/io/network/vnet/ethernetaccess.h>
#include <emulator/io/network/networkmanager.h>
#include <emulator/slots/slotcontrol.h>
#include <emulator/cpu/core.h>
#include <emulator/ports/models/sprinter/sprinterbios.h>
#include <emulator/sound/midi/midicontrol.h>
#include <emulator/state/devicecatalog.h>
#include <emulator/state/devicestate.h>
#include <debugger/ports/nextregwrite.h>
#include <emulator/io/z80n/nextregjournal.h>
#include <emulator/io/z80n/nextdivmmcjournal.h>
#include <emulator/io/z80n/nextintjournal.h>
#include <emulator/io/z80n/nextsdjournal.h>
#include <emulator/io/z80n/nextreportquery.h>
#include <json/json.h>

#include <cstdio>
#include <cstdlib>

#include "../emulator_api.h"
#include "../common/statenode_json.h"
#include "common/stringhelper.h"

using namespace drogon;

namespace api
{
namespace v1
{

void addCorsHeaders(HttpResponsePtr& resp);

namespace
{
void ReplyNotFound(const std::string& message, std::function<void(const HttpResponsePtr&)>& callback,
                   HttpStatusCode code = HttpStatusCode::k404NotFound)
{
    Json::Value error;
    error["error"] = code == HttpStatusCode::k404NotFound            ? "Not Found"
                     : code == HttpStatusCode::k409Conflict          ? "Conflict"
                     : code == HttpStatusCode::k500InternalServerError ? "Internal Server Error"
                     : code == HttpStatusCode::k503ServiceUnavailable ? "Service Unavailable"
                                                                      : "Bad Request";
    error["message"] = message;
    auto resp = HttpResponse::newHttpJsonResponse(error);
    resp->setStatusCode(code);
    addCorsHeaders(resp);
    callback(resp);
}

/// A report whose `available` is false is answered as 404 with its description
void ReplyState(const StateNode& node, std::function<void(const HttpResponsePtr&)>& callback)
{
    const StateNode* available = node.find("available");
    if (available && available->kind == StateNode::Kind::Bool && !available->b)
    {
        const StateNode* description = node.find("description");
        ReplyNotFound(description ? description->s : "state not available", callback);
        return;
    }
    auto resp = HttpResponse::newHttpJsonResponse(StateNodeToJson(node));
    addCorsHeaders(resp);
    callback(resp);
}

bool ParseIndex(const std::string& text, int& out)
{
    try
    {
        out = std::stoi(text);
        return true;
    }
    catch (const std::exception&)
    {
        return false;
    }
}

std::string MultipleEmulatorsMessage(size_t count, const char* path)
{
    return count == 0 ? std::string("No emulator available (none running)")
                      : std::string("Multiple emulators running. Please specify emulator ID in path: ") + path;
}
}  // namespace

/// Shared with the audio endpoints (state_audio_api.cpp): a DeviceState
/// report as JSON, or 404 with its description when `available` is false
void ReplyDeviceState(const StateNode& node, std::function<void(const HttpResponsePtr&)>& callback)
{
    ReplyState(node, callback);
}

/// @brief GET /api/v1/emulator/{id}/state/audio/fm
void EmulatorAPI::getStateAudioFM(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                                  const std::string& id) const
{
    (void)req;
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    ReplyState(DeviceState::Fm(emulator->GetContext()), callback);
}

/// @brief GET /api/v1/emulator/{id}/state/audio/fm/{chip}
void EmulatorAPI::getStateAudioFMIndex(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                                       const std::string& id, const std::string& chip) const
{
    (void)req;
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    int index = -1;
    if (!ParseIndex(chip, index))
        return ReplyNotFound("Invalid chip index (must be integer)", callback, HttpStatusCode::k400BadRequest);
    ReplyState(DeviceState::FmChip(emulator->GetContext(), index), callback);
}

/// @brief GET /api/v1/emulator/{id}/state/audio/moonsound
void EmulatorAPI::getStateAudioMoonSound(const HttpRequestPtr& req,
                                         std::function<void(const HttpResponsePtr&)>&& callback,
                                         const std::string& id) const
{
    (void)req;
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    ReplyState(DeviceState::MoonSound(emulator->GetContext()), callback);
}

/// @brief GET /api/v1/emulator/{id}/state/audio/multisound
void EmulatorAPI::getStateAudioMultiSound(const HttpRequestPtr& req,
                                          std::function<void(const HttpResponsePtr&)>&& callback,
                                          const std::string& id) const
{
    (void)req;
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    ReplyState(DeviceState::MultiSound(emulator->GetContext()), callback);
}

/// @brief GET /api/v1/emulator/{id}/state/audio/ultrags
void EmulatorAPI::getStateAudioUltraGs(const HttpRequestPtr& req,
                                       std::function<void(const HttpResponsePtr&)>&& callback,
                                       const std::string& id) const
{
    (void)req;
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    ReplyState(DeviceState::UltraGs(emulator->GetContext()), callback);
}

/// @brief GET /api/v1/emulator/{id}/state/audio/wildsound
void EmulatorAPI::getStateAudioWildSound(const HttpRequestPtr& req,
                                         std::function<void(const HttpResponsePtr&)>&& callback,
                                         const std::string& id) const
{
    (void)req;
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    ReplyState(DeviceState::WildSound(emulator->GetContext()), callback);
}

/// @brief GET /api/v1/emulator/{id}/state/audio/midi
void EmulatorAPI::getStateAudioMidi(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                                    const std::string& id) const
{
    (void)req;
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    ReplyState(DeviceState::Midi(emulator->GetContext()), callback);
}

/// @brief POST /api/v1/emulator/{id}/control/audio/midi  {"action": "panic"}
/// panic: every voice of the MIDI synthesizer stops (MidiControl), at the next instruction boundary as a TTD live
/// input; 404 without a synthesizer, 409 while a TTD replay owns the input
void EmulatorAPI::postControlAudioMidi(const HttpRequestPtr& req,
                                       std::function<void(const HttpResponsePtr&)>&& callback,
                                       const std::string& id) const
{
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    auto json = req->getJsonObject();
    const std::string action = json ? json->get("action", "").asString() : req->getParameter("action");
    const MidiControlReply reply = MidiControl::Execute(emulator->GetContext(), action);
    auto resp = HttpResponse::newHttpJsonResponse(StateNodeToJson(reply.ToValue()));
    resp->setStatusCode(static_cast<HttpStatusCode>(reply.httpStatus));
    addCorsHeaders(resp);
    callback(resp);
}

/// @brief GET /api/v1/emulator/{id}/state/audio/moonsound/{fm|pcm}
void EmulatorAPI::getStateAudioMoonSoundPart(const HttpRequestPtr& req,
                                             std::function<void(const HttpResponsePtr&)>&& callback,
                                             const std::string& id, const std::string& part) const
{
    (void)req;
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    if (part == "fm")
        return ReplyState(DeviceState::MoonSoundFm(emulator->GetContext()), callback);
    if (part == "pcm")
        return ReplyState(DeviceState::MoonSoundPcm(emulator->GetContext()), callback);
    ReplyNotFound("Unknown MoonSound part '" + part + "' (fm or pcm)", callback, HttpStatusCode::k400BadRequest);
}

void EmulatorAPI::getStateAudioMoonSoundActive(const HttpRequestPtr& req,
                                               std::function<void(const HttpResponsePtr&)>&& callback) const
{
    auto emulator = getEmulatorWithGlobalSelection();
    if (!emulator)
    {
        const size_t count = EmulatorManager::GetInstance()->GetEmulatorIds().size();
        return ReplyNotFound(MultipleEmulatorsMessage(count, "/api/v1/emulator/{id}/state/audio/moonsound"), callback,
                             count == 0 ? HttpStatusCode::k404NotFound : HttpStatusCode::k400BadRequest);
    }
    getStateAudioMoonSound(req, std::move(callback), emulator->GetId());
}

void EmulatorAPI::getStateAudioMoonSoundPartActive(const HttpRequestPtr& req,
                                                   std::function<void(const HttpResponsePtr&)>&& callback,
                                                   const std::string& part) const
{
    auto emulator = getEmulatorWithGlobalSelection();
    if (!emulator)
    {
        const size_t count = EmulatorManager::GetInstance()->GetEmulatorIds().size();
        return ReplyNotFound(MultipleEmulatorsMessage(count, "/api/v1/emulator/{id}/state/audio/moonsound/{part}"),
                             callback, count == 0 ? HttpStatusCode::k404NotFound : HttpStatusCode::k400BadRequest);
    }
    getStateAudioMoonSoundPart(req, std::move(callback), emulator->GetId(), part);
}

/// @brief GET /api/v1/emulator/{id}/state/fdc
void EmulatorAPI::getStateFdc(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                              const std::string& id) const
{
    (void)req;
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    ReplyState(DeviceState::Fdc(emulator->GetContext()), callback);
}

void EmulatorAPI::getStateAudioFMActive(const HttpRequestPtr& req,
                                        std::function<void(const HttpResponsePtr&)>&& callback) const
{
    auto emulator = getEmulatorWithGlobalSelection();
    if (!emulator)
    {
        const size_t count = EmulatorManager::GetInstance()->GetEmulatorIds().size();
        return ReplyNotFound(MultipleEmulatorsMessage(count, "/api/v1/emulator/{id}/state/audio/fm"), callback,
                             count == 0 ? HttpStatusCode::k404NotFound : HttpStatusCode::k400BadRequest);
    }
    getStateAudioFM(req, std::move(callback), emulator->GetId());
}

void EmulatorAPI::getStateAudioFMIndexActive(const HttpRequestPtr& req,
                                             std::function<void(const HttpResponsePtr&)>&& callback,
                                             const std::string& chip) const
{
    auto emulator = getEmulatorWithGlobalSelection();
    if (!emulator)
    {
        const size_t count = EmulatorManager::GetInstance()->GetEmulatorIds().size();
        return ReplyNotFound(MultipleEmulatorsMessage(count, "/api/v1/emulator/{id}/state/audio/fm/{chip}"), callback,
                             count == 0 ? HttpStatusCode::k404NotFound : HttpStatusCode::k400BadRequest);
    }
    getStateAudioFMIndex(req, std::move(callback), emulator->GetId(), chip);
}

void EmulatorAPI::getStateFdcActive(const HttpRequestPtr& req,
                                    std::function<void(const HttpResponsePtr&)>&& callback) const
{
    auto emulator = getEmulatorWithGlobalSelection();
    if (!emulator)
    {
        const size_t count = EmulatorManager::GetInstance()->GetEmulatorIds().size();
        return ReplyNotFound(MultipleEmulatorsMessage(count, "/api/v1/emulator/{id}/state/fdc"), callback,
                             count == 0 ? HttpStatusCode::k404NotFound : HttpStatusCode::k400BadRequest);
    }
    getStateFdc(req, std::move(callback), emulator->GetId());
}

/// @brief GET /api/v1/emulator/{id}/state/devices[?all=1] - the state reports this machine has (DeviceState::Catalog)
void EmulatorAPI::getStateDevices(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                                  const std::string& id) const
{
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    // ?all=1: the absent reports too, each with why
    const bool all = req->getParameter("all") == "1" || req->getParameter("all") == "true";
    ReplyState(DeviceState::Catalog(emulator->GetContext(), all), callback);
}

void EmulatorAPI::getStateDevicesActive(const HttpRequestPtr& req,
                                        std::function<void(const HttpResponsePtr&)>&& callback) const
{
    auto emulator = getEmulatorWithGlobalSelection();
    if (!emulator)
    {
        const size_t count = EmulatorManager::GetInstance()->GetEmulatorIds().size();
        return ReplyNotFound(MultipleEmulatorsMessage(count, "/api/v1/emulator/{id}/state/devices"), callback,
                             count == 0 ? HttpStatusCode::k404NotFound : HttpStatusCode::k400BadRequest);
    }
    getStateDevices(req, std::move(callback), emulator->GetId());
}

/// @brief GET /api/v1/emulator/{id}/state/contention
void EmulatorAPI::getStateContention(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                                     const std::string& id) const
{
    (void)req;
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    ReplyState(DeviceState::Contention(emulator->GetContext()), callback);
}

void EmulatorAPI::getStateContentionActive(const HttpRequestPtr& req,
                                           std::function<void(const HttpResponsePtr&)>&& callback) const
{
    auto emulator = getEmulatorWithGlobalSelection();
    if (!emulator)
    {
        const size_t count = EmulatorManager::GetInstance()->GetEmulatorIds().size();
        return ReplyNotFound(MultipleEmulatorsMessage(count, "/api/v1/emulator/{id}/state/contention"), callback,
                             count == 0 ? HttpStatusCode::k404NotFound : HttpStatusCode::k400BadRequest);
    }
    getStateContention(req, std::move(callback), emulator->GetId());
}

/// @brief GET /api/v1/emulator/{id}/state/interrupts - the frame INT pulse statistics (DeviceState::Interrupts)
void EmulatorAPI::getStateInterrupts(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                                     const std::string& id) const
{
    (void)req;
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    ReplyState(DeviceState::Interrupts(emulator->GetContext()), callback);
}

void EmulatorAPI::getStateInterruptsActive(const HttpRequestPtr& req,
                                           std::function<void(const HttpResponsePtr&)>&& callback) const
{
    auto emulator = getEmulatorWithGlobalSelection();
    if (!emulator)
    {
        const size_t count = EmulatorManager::GetInstance()->GetEmulatorIds().size();
        return ReplyNotFound(MultipleEmulatorsMessage(count, "/api/v1/emulator/{id}/state/interrupts"), callback,
                             count == 0 ? HttpStatusCode::k404NotFound : HttpStatusCode::k400BadRequest);
    }
    getStateInterrupts(req, std::move(callback), emulator->GetId());
}

/// @brief GET /api/v1/emulator/{id}/state/ide - the IDE board (DeviceState::Ide); 404 without one
void EmulatorAPI::getStateIde(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                              const std::string& id) const
{
    (void)req;
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    ReplyState(DeviceState::Ide(emulator->GetContext()), callback);
}

void EmulatorAPI::getStateIdeActive(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback) const
{
    auto emulator = getEmulatorWithGlobalSelection();
    if (!emulator)
    {
        const size_t count = EmulatorManager::GetInstance()->GetEmulatorIds().size();
        return ReplyNotFound(MultipleEmulatorsMessage(count, "/api/v1/emulator/{id}/state/ide"), callback,
                             count == 0 ? HttpStatusCode::k404NotFound : HttpStatusCode::k400BadRequest);
    }
    getStateIde(req, std::move(callback), emulator->GetId());
}

/// @brief GET /api/v1/emulator/{id}/state/tsconf - the TS-Conf machine (DeviceState::TsConf); 404 on other machines
void EmulatorAPI::getStateTsConf(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                                 const std::string& id) const
{
    (void)req;
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    ReplyState(DeviceState::TsConf(emulator->GetContext()), callback);
}

void EmulatorAPI::getStateTsConfActive(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback) const
{
    auto emulator = getEmulatorWithGlobalSelection();
    if (!emulator)
    {
        const size_t count = EmulatorManager::GetInstance()->GetEmulatorIds().size();
        return ReplyNotFound(MultipleEmulatorsMessage(count, "/api/v1/emulator/{id}/state/tsconf"), callback,
                             count == 0 ? HttpStatusCode::k404NotFound : HttpStatusCode::k400BadRequest);
    }
    getStateTsConf(req, std::move(callback), emulator->GetId());
}

/// @brief GET /api/v1/emulator/{id}/state/tsconf/tsu - TSU objects and CRAM (DeviceState::TsConfTsu); 404 on other machines
void EmulatorAPI::getStateTsConfTsu(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                                    const std::string& id) const
{
    (void)req;
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    ReplyState(DeviceState::TsConfTsu(emulator->GetContext()), callback);
}


/// region <Next>

/// @brief GET /api/v1/emulator/{id}/state/next - the ZX Spectrum Next (DeviceState::Next); "available": false elsewhere
void EmulatorAPI::getStateNext(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                               const std::string& id) const
{
    (void)req;
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    ReplyState(DeviceState::Next(emulator->GetContext()), callback);
}

void EmulatorAPI::getStateNextActive(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback) const
{
    auto emulator = getEmulatorWithGlobalSelection();
    if (!emulator)
    {
        const size_t count = EmulatorManager::GetInstance()->GetEmulatorIds().size();
        return ReplyNotFound(MultipleEmulatorsMessage(count, "/api/v1/emulator/{id}/state/next"), callback,
                             count == 0 ? HttpStatusCode::k404NotFound : HttpStatusCode::k400BadRequest);
    }
    getStateNext(req, std::move(callback), emulator->GetId());
}

/// @brief GET /api/v1/emulator/{id}/state/next/reg-journal?regs=&sources=&since=&from=&to=&limit= - who wrote which NextREG, when and
/// through which door (DeviceState::NextRegJournalReport)
void EmulatorAPI::getStateNextRegJournal(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                                         const std::string& id) const
{
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    NextRegJournalQuery query;
    std::string error;
    if (!NextRegJournalQueryFromStrings(req->getParameter("regs"), req->getParameter("sources"), req->getParameter("since"),
                                        req->getParameter("from"), req->getParameter("to"), req->getParameter("limit"), query,
                                        error))
        return ReplyNotFound(error, callback, HttpStatusCode::k400BadRequest);
    ReplyState(DeviceState::NextRegJournalReport(emulator->GetContext(), query), callback);
}

/// @brief POST /api/v1/emulator/{id}/next/reg-journal {"enabled": true|false, "clear": true, "capacity": N} - switch, clear or
/// resize the NextREG write journal (DeviceState::NextRegJournalControl)
void EmulatorAPI::postNextRegJournal(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                                     const std::string& id) const
{
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    auto body = req->getJsonObject();
    int enable = -1;
    bool clear = false;
    size_t capacity = 0;
    if (body && body->isMember("enabled"))
        enable = (*body)["enabled"].asBool() ? 1 : 0;
    if (body && body->isMember("clear"))
        clear = (*body)["clear"].asBool();
    if (body && body->isMember("capacity"))
        capacity = static_cast<size_t>((*body)["capacity"].asUInt64());
    ReplyState(DeviceState::NextRegJournalControl(emulator->GetContext(), enable, clear, capacity), callback);
}

/// @brief GET /api/v1/emulator/{id}/state/next/sd?kinds=&card=&since=&from=&to=&limit= - the SD cards as the program sees them, the SPI
/// engine and the SD journal (DeviceState::NextSdReport)
void EmulatorAPI::getStateNextSd(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                                 const std::string& id) const
{
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    NextSdJournalQuery query;
    std::string error;
    if (!NextSdJournalQueryFromStrings(req->getParameter("kinds"), req->getParameter("card"), req->getParameter("since"),
                                       req->getParameter("from"), req->getParameter("to"), req->getParameter("limit"), query, error))
        return ReplyNotFound(error, callback, HttpStatusCode::k400BadRequest);
    ReplyState(DeviceState::NextSdReport(emulator->GetContext(), query), callback);
}

/// @brief POST /api/v1/emulator/{id}/next/sd-journal {"enabled": true|false, "clear": true, "capacity": N} - switch, clear or resize the
/// SD journal (DeviceState::NextSdJournalControl)
void EmulatorAPI::postNextSdJournal(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                                    const std::string& id) const
{
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    auto body = req->getJsonObject();
    int enable = -1;
    bool clear = false;
    size_t capacity = 0;
    if (body && body->isMember("enabled"))
        enable = (*body)["enabled"].asBool() ? 1 : 0;
    if (body && body->isMember("clear"))
        clear = (*body)["clear"].asBool();
    if (body && body->isMember("capacity"))
        capacity = static_cast<size_t>((*body)["capacity"].asUInt64());
    ReplyState(DeviceState::NextSdJournalControl(emulator->GetContext(), enable, clear, capacity), callback);
}

/// @brief GET /api/v1/emulator/{id}/state/next/divmmc?kinds=&since=&from=&to=&limit= - the DivMMC, its automap entries and the DivMMC journal (DeviceState::NextDivMmcReport)
void EmulatorAPI::getStateNextDivMmc(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                                 const std::string& id) const
{
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    NextDivMmcJournalQuery query;
    std::string error;
    if (!NextDivMmcJournalQueryFromStrings(req->getParameter("kinds"), req->getParameter("since"),
                                       req->getParameter("from"), req->getParameter("to"), req->getParameter("limit"), query, error))
        return ReplyNotFound(error, callback, HttpStatusCode::k400BadRequest);
    ReplyState(DeviceState::NextDivMmcReport(emulator->GetContext(), query), callback);
}

/// @brief POST /api/v1/emulator/{id}/next/divmmc-journal {"enabled": true|false, "clear": true, "capacity": N} - switch, clear or resize the
/// DivMMC journal (DeviceState::NextDivMmcJournalControl)
void EmulatorAPI::postNextDivMmcJournal(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                                    const std::string& id) const
{
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    auto body = req->getJsonObject();
    int enable = -1;
    bool clear = false;
    size_t capacity = 0;
    if (body && body->isMember("enabled"))
        enable = (*body)["enabled"].asBool() ? 1 : 0;
    if (body && body->isMember("clear"))
        clear = (*body)["clear"].asBool();
    if (body && body->isMember("capacity"))
        capacity = static_cast<size_t>((*body)["capacity"].asUInt64());
    ReplyState(DeviceState::NextDivMmcJournalControl(emulator->GetContext(), enable, clear, capacity), callback);
}

/// @brief GET /api/v1/emulator/{id}/state/next/nmi?kinds=&since=&from=&to=&limit= - the NMI sources, the Multiface, interrupts, reset and the
/// interrupt / NMI / reset journal (DeviceState::NextNmiReport)
void EmulatorAPI::getStateNextNmi(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                                  const std::string& id) const
{
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    NextIntJournalQuery query;
    std::string error;
    if (!NextIntJournalQueryFromStrings(req->getParameter("kinds"), req->getParameter("since"), req->getParameter("from"),
                                        req->getParameter("to"), req->getParameter("limit"), query, error))
        return ReplyNotFound(error, callback, HttpStatusCode::k400BadRequest);
    ReplyState(DeviceState::NextNmiReport(emulator->GetContext(), query), callback);
}

/// @brief GET /api/v1/emulator/{id}/state/next/audio - the Next's sound as configured (DeviceState::NextAudioReport)
void EmulatorAPI::getStateNextAudio(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                                    const std::string& id) const
{
    (void)req;
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    ReplyState(DeviceState::NextAudioReport(emulator->GetContext()), callback);
}

/// @brief GET /api/v1/emulator/{id}/state/next/input - the Next's joystick modes and the Kempston port (DeviceState::NextInputReport)
void EmulatorAPI::getStateNextInput(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                                    const std::string& id) const
{
    (void)req;
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    ReplyState(DeviceState::NextInputReport(emulator->GetContext()), callback);
}

/// @brief GET /api/v1/emulator/{id}/state/next/uart - the Next's two UARTs (DeviceState::NextUartReport)
void EmulatorAPI::getStateNextUart(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                                   const std::string& id) const
{
    (void)req;
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    ReplyState(DeviceState::NextUartReport(emulator->GetContext()), callback);
}

/// @brief POST /api/v1/emulator/{id}/next/nmi-journal {"enabled": true|false, "clear": true, "capacity": N} - switch, clear or resize the
/// interrupt / NMI / reset journal (DeviceState::NextNmiJournalControl)
void EmulatorAPI::postNextNmiJournal(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                                     const std::string& id) const
{
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    auto body = req->getJsonObject();
    int enable = -1;
    bool clear = false;
    size_t capacity = 0;
    if (body && body->isMember("enabled"))
        enable = (*body)["enabled"].asBool() ? 1 : 0;
    if (body && body->isMember("clear"))
        clear = (*body)["clear"].asBool();
    if (body && body->isMember("capacity"))
        capacity = static_cast<size_t>((*body)["capacity"].asUInt64());
    ReplyState(DeviceState::NextNmiJournalControl(emulator->GetContext(), enable, clear, capacity), callback);
}

/// @brief GET /api/v1/emulator/{id}/state/next/magic-port?since=&limit= - the magic debug port (DeviceState::NextMagicPortReport)
void EmulatorAPI::getStateNextMagicPort(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                                        const std::string& id) const
{
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    uint64_t since = 0;
    size_t limit = 200;
    try
    {
        if (!req->getParameter("since").empty())
            since = std::stoull(req->getParameter("since"));
        if (!req->getParameter("limit").empty())
            limit = static_cast<size_t>(std::stoull(req->getParameter("limit")));
    }
    catch (const std::exception&)
    {
        return ReplyNotFound("since and limit are numbers", callback, HttpStatusCode::k400BadRequest);
    }
    ReplyState(DeviceState::NextMagicPortReport(emulator->GetContext(), since, limit), callback);
}

/// @brief POST /api/v1/emulator/{id}/next/magic-port {"enabled": true|false, "port": N, "mode": "hex|dec|ascii|line", "clear": true} - switch the
/// magic port, choose its port and mode, clear its output (DeviceState::NextMagicPortControl)
void EmulatorAPI::postNextMagicPort(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                                    const std::string& id) const
{
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    auto body = req->getJsonObject();
    int enable = -1;
    int port = -1;
    bool clear = false;
    std::string mode;
    constexpr Json::UInt64 kMaxPort = 0xFFFF;
    if (body && body->isMember("enabled"))
        enable = (*body)["enabled"].asBool() ? 1 : 0;
    if (body && body->isMember("port"))
    {
        if (!(*body)["port"].isIntegral() || (*body)["port"].asInt64() < 0 || static_cast<Json::UInt64>((*body)["port"].asInt64()) > kMaxPort)
            return ReplyNotFound("port is 0..65535", callback, HttpStatusCode::k400BadRequest);
        port = (*body)["port"].asInt();
    }
    if (body && body->isMember("mode"))
        mode = (*body)["mode"].asString();
    if (body && body->isMember("clear"))
        clear = (*body)["clear"].asBool();
    StateNode result = DeviceState::NextMagicPortControl(emulator->GetContext(), enable, port, mode, clear);
    if (const StateNode* refused = result.find("error"))
        return ReplyNotFound(refused->s, callback, HttpStatusCode::k400BadRequest);
    ReplyState(result, callback);
}

/// @brief GET /api/v1/emulator/{id}/state/next/pixel?x=&y=&sx= - the pixel inspector (DeviceState::NextPixel; design-layer-capture.md): which layer
/// won the pixel (x 0-319, y 0-255, sub-pixel sx 0 / 1) of the last captured frame, its colour, per layer whether it painted and why not / why
/// it lost, and the source addresses. 400 bad query, 409 not a Next, the layer capture off or no frame yet
void EmulatorAPI::getStateNextPixel(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                                    const std::string& id) const
{
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    NextPixelQuery query;
    std::string error;
    if (!NextPixelQueryFromStrings(req->getParameter("x"), req->getParameter("y"), req->getParameter("sx"), query, error))
        return ReplyNotFound(error, callback, HttpStatusCode::k400BadRequest);
    const StateNode report = DeviceState::NextPixel(emulator->GetContext(), query);
    const StateNode* available = report.find("available");
    if (available && available->kind == StateNode::Kind::Bool && !available->b)
        return ReplyNotFound("This machine is not a ZX Spectrum Next", callback, HttpStatusCode::k409Conflict);
    const StateNode* ok = report.find("ok");
    if (ok && ok->kind == StateNode::Kind::Bool && !ok->b)
    {
        const StateNode* message = report.find("message");
        const StateNode* status = report.find("status");
        return ReplyNotFound((status ? status->s + ": " : std::string()) + (message ? message->s : std::string("no frame")), callback,
                             status && status->s == "bad-parameter" ? HttpStatusCode::k400BadRequest : HttpStatusCode::k409Conflict);
    }
    ReplyState(report, callback);
}

/// @brief POST /api/v1/emulator/{id}/next/layer-capture {"enabled": true|false} - switch the per-layer record of the Next screen
/// (DeviceState::NextLayerCaptureControl; takes effect at the next frame start). An empty body or {} only reports. 409 on another machine
void EmulatorAPI::postNextLayerCapture(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                                       const std::string& id) const
{
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    int enable = -1;
    if (auto body = req->getJsonObject())
    {
        if (body->isMember("enabled"))
        {
            if (!(*body)["enabled"].isBool())
                return ReplyNotFound("'enabled' must be true or false", callback, HttpStatusCode::k400BadRequest);
            enable = (*body)["enabled"].asBool() ? 1 : 0;
        }
    }
    const StateNode result = DeviceState::NextLayerCaptureControl(emulator->GetContext(), enable);
    const StateNode* available = result.find("available");
    if (available && available->kind == StateNode::Kind::Bool && !available->b)
        return ReplyNotFound("This machine is not a ZX Spectrum Next", callback, HttpStatusCode::k409Conflict);
    ReplyState(result, callback);
}

/// @brief GET /api/v1/emulator/{id}/state/next/dma - the DMA programmed and running (DeviceState::NextDma; no side effect on the read sequence)
void EmulatorAPI::getStateNextDma(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                                  const std::string& id) const
{
    (void)req;
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    ReplyState(DeviceState::NextDma(emulator->GetContext()), callback);
}

/// @brief GET /api/v1/emulator/{id}/state/next/video - layers, ULA / Layer 2 / tilemap / sprites switches, clip windows, raster
/// (DeviceState::NextVideo)
void EmulatorAPI::getStateNextVideo(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                                    const std::string& id) const
{
    (void)req;
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    ReplyState(DeviceState::NextVideo(emulator->GetContext()), callback);
}

/// @brief GET /api/v1/emulator/{id}/state/next/palette?palette=&range= - the 9-bit palettes (DeviceState::NextPalette)
void EmulatorAPI::getStateNextPalette(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                                      const std::string& id) const
{
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    NextPaletteQuery query;
    std::string error;
    if (!NextPaletteQueryFromStrings(req->getParameter("palette"), req->getParameter("range"), query, error))
        return ReplyNotFound(error, callback, HttpStatusCode::k400BadRequest);
    ReplyState(DeviceState::NextPalette(emulator->GetContext(), query), callback);
}

/// @brief GET /api/v1/emulator/{id}/state/next/ports?port=&access= - the internal port enable word and, with `port`, which device
/// answers a read / write (DeviceState::NextPorts)
void EmulatorAPI::getStateNextPorts(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                                    const std::string& id) const
{
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    NextPortsQuery query;
    std::string error;
    if (!NextPortsQueryFromStrings(req->getParameter("port"), req->getParameter("access"), query, error))
        return ReplyNotFound(error, callback, HttpStatusCode::k400BadRequest);
    ReplyState(DeviceState::NextPorts(emulator->GetContext(), query), callback);
}

/// @brief GET /api/v1/emulator/{id}/state/next/copper?from=&count=&raw= - the copper list as a disassembly, the control mode, the pc
/// (DeviceState::NextCopper)
void EmulatorAPI::getStateNextCopper(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                                     const std::string& id) const
{
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    NextCopperQuery query;
    std::string error;
    if (!NextCopperQueryFromStrings(req->getParameter("from"), req->getParameter("count"), req->getParameter("raw"), query, error))
        return ReplyNotFound(error, callback, HttpStatusCode::k400BadRequest);
    ReplyState(DeviceState::NextCopper(emulator->GetContext(), query), callback);
}

/// @brief GET /api/v1/emulator/{id}/state/next/sprites?from=&count=&all= - the sprite attributes decoded, the switches, the pattern memory
/// summary (DeviceState::NextSprites)
void EmulatorAPI::getStateNextSprites(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                                      const std::string& id) const
{
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    NextSpritesQuery query;
    std::string error;
    if (!NextSpritesQueryFromStrings(req->getParameter("from"), req->getParameter("count"), req->getParameter("all"), query, error))
        return ReplyNotFound(error, callback, HttpStatusCode::k400BadRequest);
    ReplyState(DeviceState::NextSprites(emulator->GetContext(), query), callback);
}

/// @brief GET /api/v1/emulator/{id}/state/next/nextreg?reg=&changed= - one NextREG with its decoded bits, or all (DeviceState::NextRegRead)
void EmulatorAPI::getStateNextNextReg(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                                      const std::string& id) const
{
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    NextRegReadQuery query;
    std::string error;
    if (!NextRegReadQueryFromStrings(req->getParameter("reg"), req->getParameter("changed"), query, error))
        return ReplyNotFound(error, callback, HttpStatusCode::k400BadRequest);
    ReplyState(DeviceState::NextRegRead(emulator->GetContext(), query), callback);
}

/// @brief POST /api/v1/emulator/{id}/next/nextreg {"reg": 7, "value": 3, "door": "nextreg"|"port"|"internal"} - write a NextREG through
/// the board's single write choke point, where nothing else drives the machine (NextRegWriteControl): 400 bad body, 409 not a Next,
/// 503 no coherent moment
void EmulatorAPI::postNextNextReg(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                                  const std::string& id) const
{
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    auto body = req->getJsonObject();
    if (!body || !body->isMember("reg") || !body->isMember("value"))
        return ReplyNotFound("Request must contain 'reg' and 'value'", callback, HttpStatusCode::k400BadRequest);
    // a JSON number is the value itself, a string is hex text ("07", "0x07", "#07")
    auto text = [](const Json::Value& v) { return v.isString() ? v.asString() : (v.isIntegral() ? StringHelper::Format("%x", v.asUInt()) : std::string()); };
    uint8_t reg = 0, value = 0;
    std::string error;
    if (!NextRegWriteControl::Parse(text((*body)["reg"]), text((*body)["value"]), reg, value, error))
        return ReplyNotFound(error, callback, HttpStatusCode::k400BadRequest);
    NextRegWriteControl::Door door = NextRegWriteControl::Door::NextReg;
    if (body->isMember("door") && !NextRegWriteControl::ParseDoor((*body)["door"].asString(), door))
        return ReplyNotFound("door must be nextreg, port or internal", callback, HttpStatusCode::k400BadRequest);
    const NextRegWriteControl::Result result = NextRegWriteControl::Write(emulator.get(), reg, value, door, "webapi");
    if (result.notNext)
        return ReplyNotFound(result.error, callback, HttpStatusCode::k409Conflict);
    if (result.busy)
        return ReplyNotFound(result.error, callback, HttpStatusCode::k503ServiceUnavailable);
    if (!result.ok)
        return ReplyNotFound(result.error, callback, HttpStatusCode::k500InternalServerError);
    ReplyState(NextRegWriteControl::ToState(result), callback);
}

/// @brief GET /api/v1/emulator/{id}/state/next/regs - every NextREG with access, value and reset (the next_regs report)
void EmulatorAPI::getStateNextRegs(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                                   const std::string& id) const
{
    (void)req;
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    ReplyState(DeviceState::NextRegs(emulator->GetContext()), callback);
}

/// @brief GET /api/v1/emulator/{id}/state/next/mmu - the eight 8K slots (the next_mmu report)
void EmulatorAPI::getStateNextMmu(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                                  const std::string& id) const
{
    (void)req;
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    ReplyState(DeviceState::NextMmu(emulator->GetContext()), callback);
}

/// endregion </Next>

/// region <Sprinter>

/// @brief GET /api/v1/emulator/{id}/state/sprinter - the Sprinter Sp2000 (DeviceState::Sprinter); 404 on other machines
void EmulatorAPI::getStateSprinter(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                                   const std::string& id) const
{
    (void)req;
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    ReplyState(DeviceState::Sprinter(emulator->GetContext()), callback);
}

void EmulatorAPI::getStateSprinterActive(const HttpRequestPtr& req,
                                         std::function<void(const HttpResponsePtr&)>&& callback) const
{
    auto emulator = getEmulatorWithGlobalSelection();
    if (!emulator)
    {
        const size_t count = EmulatorManager::GetInstance()->GetEmulatorIds().size();
        return ReplyNotFound(MultipleEmulatorsMessage(count, "/api/v1/emulator/{id}/state/sprinter"), callback,
                             count == 0 ? HttpStatusCode::k404NotFound : HttpStatusCode::k400BadRequest);
    }
    getStateSprinter(req, std::move(callback), emulator->GetId());
}

/// @brief GET /api/v1/emulator/{id}/state/sprinter/ports?map=&dos=&pn5=&rw= - the decoded port table
/// (DeviceState::SprinterPortTable); unset parameters = the machine's current map / DOS / PN5, both directions
void EmulatorAPI::getStateSprinterPorts(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                                        const std::string& id) const
{
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    DeviceState::SprinterPortQuery query;
    std::string error;
    if (!DeviceState::SprinterPortQueryFromStrings(req->getParameter("map"), req->getParameter("dos"),
                                                   req->getParameter("pn5"), req->getParameter("rw"), query, error))
        return ReplyNotFound(error, callback, HttpStatusCode::k400BadRequest);
    ReplyState(DeviceState::SprinterPortTable(emulator->GetContext(), query), callback);
}

/// @brief GET /api/v1/emulator/{id}/state/sprinter/ports/lookup?port=21BC&rw=w - one port: index, code, name
/// (DeviceState::SprinterPortLookup); the port is hex (#, 0x or a plain hex number)
void EmulatorAPI::getStateSprinterPortLookup(const HttpRequestPtr& req,
                                             std::function<void(const HttpResponsePtr&)>&& callback,
                                             const std::string& id) const
{
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    uint16_t port = 0;
    if (!DeviceState::SprinterPortFromString(req->getParameter("port"), port))
        return ReplyNotFound("port is required: a 16-bit hex port (21BC, #21BC or 0x21BC)", callback,
                             HttpStatusCode::k400BadRequest);
    DeviceState::SprinterPortQuery query;
    std::string error;
    if (!DeviceState::SprinterPortQueryFromStrings(req->getParameter("map"), req->getParameter("dos"),
                                                   req->getParameter("pn5"), req->getParameter("rw"), query, error))
        return ReplyNotFound(error, callback, HttpStatusCode::k400BadRequest);
    ReplyState(DeviceState::SprinterPortLookup(emulator->GetContext(), port, query), callback);
}

/// @brief GET /api/v1/emulator/{id}/state/sprinter/text - the screen text of the mode table's text squares
/// (DeviceState::SprinterText): BIOS SETUP and DSS screens, which the ZX screen OCR cannot read
void EmulatorAPI::getStateSprinterText(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                                       const std::string& id) const
{
    (void)req;
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    ReplyState(DeviceState::SprinterText(emulator->GetContext()), callback);
}

/// @brief GET /api/v1/emulator/{id}/state/sprinter/video?page=0|1&all=0|1&squares=0|1 - the mode table per square
/// (DeviceState::SprinterVideo)
void EmulatorAPI::getStateSprinterVideo(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                                        const std::string& id) const
{
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    DeviceState::SprinterVideoQuery query;
    std::string error;
    if (!DeviceState::SprinterVideoQueryFromStrings(req->getParameter("page"), req->getParameter("all"),
                                                    req->getParameter("squares"), query, error))
        return ReplyNotFound(error, callback, HttpStatusCode::k400BadRequest);
    ReplyState(DeviceState::SprinterVideo(emulator->GetContext(), query), callback);
}

/// @brief GET /api/v1/emulator/{id}/state/sprinter/palette?k=0-7|all|used - the palettes (DeviceState::SprinterPalette)
void EmulatorAPI::getStateSprinterPalette(const HttpRequestPtr& req,
                                          std::function<void(const HttpResponsePtr&)>&& callback,
                                          const std::string& id) const
{
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    int palette = DeviceState::kSprinterPalettesUsed;
    std::string error;
    if (!DeviceState::SprinterPaletteFromString(req->getParameter("k"), palette, error))
        return ReplyNotFound(error, callback, HttpStatusCode::k400BadRequest);
    ReplyState(DeviceState::SprinterPalette(emulator->GetContext(), palette), callback);
}

/// @brief GET /api/v1/emulator/{id}/state/sprinter/sound/ring - the Covox-Blaster ring (DeviceState::SprinterSoundRing)
void EmulatorAPI::getStateSprinterSoundRing(const HttpRequestPtr& req,
                                            std::function<void(const HttpResponsePtr&)>&& callback,
                                            const std::string& id) const
{
    (void)req;
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    ReplyState(DeviceState::SprinterSoundRing(emulator->GetContext()), callback);
}

/// @brief GET /api/v1/emulator/{id}/state/sprinter/bios - the BIOS images and start options (DeviceState::SprinterBios)
void EmulatorAPI::getStateSprinterBios(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                                       const std::string& id) const
{
    (void)req;
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    ReplyState(DeviceState::SprinterBios(emulator->GetContext()), callback);
}

/// @brief POST /api/v1/emulator/{id}/sprinter/bios {"bios", "fast_start", "accel_int_suspend", "reset"} - select the
/// BIOS image and the start options; the image loads at the next reset, `reset` (default true) makes it now
void EmulatorAPI::postSprinterBios(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                                   const std::string& id) const
{
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    auto body = req->getJsonObject();
    auto text = [&](const char* key) -> std::string {
        if (!body || !body->isMember(key))
            return std::string();
        const Json::Value& v = (*body)[key];
        return v.isBool() ? (v.asBool() ? "1" : "0") : v.asString();
    };
    SprinterBios::Options options;
    std::string error;
    if (!SprinterBios::OptionsFromStrings(text("bios"), text("fast_start"), text("accel_int_suspend"), text("reset"),
                                          options, error))
        return ReplyNotFound(error, callback, HttpStatusCode::k400BadRequest);
    const StateNode report = DeviceState::SprinterBiosSelect(emulator->GetContext(), options);
    const StateNode* available = report.find("available");
    if (available && !available->b)
    {
        const StateNode* description = report.find("description");
        const bool notSprinter = description && description->s == "Not a Sprinter machine";
        return ReplyNotFound(description ? description->s : "not available", callback,
                             notSprinter ? HttpStatusCode::k404NotFound : HttpStatusCode::k400BadRequest);
    }
    ReplyState(report, callback);
}

/// @brief GET /api/v1/emulator/{id}/state/sprinter/zx-mode - the ZX (Spectrum) mode report: active, the launcher
/// configuration from the hardware and the launcher's RAM, best-matching mode file, clock, frame / INT, ROMs, the key
/// ZX port decodes (DeviceState::SprinterZxMode)
void EmulatorAPI::getStateSprinterZxMode(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                                         const std::string& id) const
{
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    const std::string deep = req->getParameter("deep");
    ReplyState(DeviceState::SprinterZxMode(emulator->GetContext(), deep != "0" && deep != "false"), callback);
}

/// @brief GET /api/v1/emulator/{id}/state/sprinter/pld-journal?kinds=&since=&from=&to=&limit=&source=live|ttd - who
/// changed the PLD's setup, when (frame, T, PC) (DeviceState::SprinterJournal)
void EmulatorAPI::getStateSprinterPldJournal(const HttpRequestPtr& req,
                                             std::function<void(const HttpResponsePtr&)>&& callback,
                                             const std::string& id) const
{
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    DeviceState::SprinterJournalQuery query;
    std::string error;
    if (!DeviceState::SprinterJournalQueryFromStrings(req->getParameter("kinds"), req->getParameter("since"),
                                                      req->getParameter("from"), req->getParameter("to"),
                                                      req->getParameter("limit"), req->getParameter("source"), query, error))
        return ReplyNotFound(error, callback, HttpStatusCode::k400BadRequest);
    ReplyState(DeviceState::SprinterJournal(emulator->GetContext(), query), callback);
}

/// @brief POST /api/v1/emulator/{id}/sprinter/pld-journal {"enabled": true|false, "clear": true} - switch / clear
/// the PLD journal (DeviceState::SprinterJournalControl)
void EmulatorAPI::postSprinterPldJournal(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                                         const std::string& id) const
{
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    auto body = req->getJsonObject();
    int enable = -1;
    bool clear = false;
    if (body && body->isMember("enabled"))
        enable = (*body)["enabled"].asBool() ? 1 : 0;
    if (body && body->isMember("clear"))
        clear = (*body)["clear"].asBool();
    ReplyState(DeviceState::SprinterJournalControl(emulator->GetContext(), enable, clear), callback);
}

/// endregion </Sprinter>

/// region <CMOS clock>

namespace
{
/// Decimal or 0x-prefixed hex, in [0, max]
bool ParseRtcNumber(const Json::Value& value, unsigned max, unsigned& out)
{
    try
    {
        unsigned long parsed = 0;
        if (value.isUInt())
            parsed = value.asUInt();
        else if (value.isString())
        {
            const std::string text = value.asString();
            size_t used = 0;
            const bool hex = text.size() > 2 && (text.compare(0, 2, "0x") == 0 || text.compare(0, 2, "0X") == 0);
            parsed = std::stoul(hex ? text.substr(2) : text, &used, hex ? 16 : 10);
            if (used != (hex ? text.size() - 2 : text.size()))
                return false;
        }
        else
            return false;
        if (parsed > max)
            return false;
        out = static_cast<unsigned>(parsed);
        return true;
    }
    catch (const std::exception&)
    {
        return false;
    }
}

/// No clock is 404, a bad range 400
void ReplyRtcError(EmulatorContext* context, const std::string& error,
                   std::function<void(const HttpResponsePtr&)>& callback)
{
    const bool noClock = RtcAccess::Find(context) == nullptr;
    ReplyNotFound(error, callback, noClock ? HttpStatusCode::k404NotFound : HttpStatusCode::k400BadRequest);
}

Json::Value CellsJson(unsigned start, const std::vector<uint8_t>& bytes)
{
    Json::Value ret;
    ret["start"] = start;
    ret["count"] = static_cast<Json::UInt>(bytes.size());
    Json::Value values(Json::arrayValue);
    std::string hex;
    char cell[4];
    for (uint8_t b : bytes)
    {
        values.append(b);
        std::snprintf(cell, sizeof(cell), "%02X", b);
        if (!hex.empty())
            hex += ' ';
        hex += cell;
    }
    ret["bytes"] = values;
    ret["hex"] = hex;
    return ret;
}
}  // namespace

/// @brief GET /api/v1/emulator/{id}/state/execution - the execution arbiter (DeviceState::Execution)
void EmulatorAPI::getStateExecution(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                                    const std::string& id) const
{
    (void)req;
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    ReplyState(DeviceState::Execution(emulator->GetContext()), callback);
}

void EmulatorAPI::getStateExecutionActive(const HttpRequestPtr& req,
                                          std::function<void(const HttpResponsePtr&)>&& callback) const
{
    auto emulator = getEmulatorWithGlobalSelection();
    if (!emulator)
    {
        const size_t count = EmulatorManager::GetInstance()->GetEmulatorIds().size();
        return ReplyNotFound(MultipleEmulatorsMessage(count, "/api/v1/emulator/{id}/state/execution"), callback,
                             count == 0 ? HttpStatusCode::k404NotFound : HttpStatusCode::k400BadRequest);
    }
    getStateExecution(req, std::move(callback), emulator->GetId());
}

/// @brief GET /api/v1/emulator/{id}/state/rtc - the CMOS clock (DeviceState::Rtc); 404 without one
void EmulatorAPI::getStateRtc(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                              const std::string& id) const
{
    (void)req;
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    ReplyState(DeviceState::Rtc(emulator->GetContext()), callback);
}

/// @brief GET /api/v1/emulator/{id}/state/profi - the ZX Profi board chips (DeviceState::ProfiPeripherals); 404 on other machines
void EmulatorAPI::getStateProfi(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                                const std::string& id) const
{
    (void)req;
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    ReplyState(DeviceState::ProfiPeripherals(emulator->GetContext()), callback);
}

void EmulatorAPI::getStateProfiActive(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback) const
{
    auto emulator = getEmulatorWithGlobalSelection();
    if (!emulator)
    {
        const size_t count = EmulatorManager::GetInstance()->GetEmulatorIds().size();
        return ReplyNotFound(MultipleEmulatorsMessage(count, "/api/v1/emulator/{id}/state/profi"), callback,
                             count == 0 ? HttpStatusCode::k404NotFound : HttpStatusCode::k400BadRequest);
    }
    getStateProfi(req, std::move(callback), emulator->GetId());
}

void EmulatorAPI::getStateRtcActive(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback) const
{
    auto emulator = getEmulatorWithGlobalSelection();
    if (!emulator)
    {
        const size_t count = EmulatorManager::GetInstance()->GetEmulatorIds().size();
        return ReplyNotFound(MultipleEmulatorsMessage(count, "/api/v1/emulator/{id}/state/rtc"), callback,
                             count == 0 ? HttpStatusCode::k404NotFound : HttpStatusCode::k400BadRequest);
    }
    getStateRtc(req, std::move(callback), emulator->GetId());
}

/// @brief GET /api/v1/emulator/{id}/state/network - network adapters (DeviceState::Network); unavailable without one
void EmulatorAPI::getStateNetwork(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                                  const std::string& id) const
{
    (void)req;
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    ReplyState(DeviceState::Network(emulator->GetContext()), callback);
}

void EmulatorAPI::getStateNetworkActive(const HttpRequestPtr& req,
                                        std::function<void(const HttpResponsePtr&)>&& callback) const
{
    auto emulator = getEmulatorWithGlobalSelection();
    if (!emulator)
    {
        const size_t count = EmulatorManager::GetInstance()->GetEmulatorIds().size();
        return ReplyNotFound(MultipleEmulatorsMessage(count, "/api/v1/emulator/{id}/state/network"), callback,
                             count == 0 ? HttpStatusCode::k404NotFound : HttpStatusCode::k400BadRequest);
    }
    getStateNetwork(req, std::move(callback), emulator->GetId());
}

/// @brief POST /api/v1/emulator/{id}/network/config - change the [NETWORK] settings at runtime
/// (NetworkManager::ParseChange: the same keys as CLI `network set` and Lua / Python network_configure) through
/// SlotControl verb network: a change of the ZX-bus cards (`card`) is a slot change applied by a restart (owner decision
/// Q11; `replaceIfIncompatible`, `dryRun`, `mediaDisposition` as for /slots), the other keys go to the restarted
/// machine; without a card change they apply in place (status "accepted")
void EmulatorAPI::postNetworkConfig(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                                    const std::string& id) const
{
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);

    auto body = req->getJsonObject();
    if (!body || !body->isObject())
        return ReplyNotFound("Body must be a JSON object, e.g. {\"card\": \"zxnetusb\", \"host_access\": true}", callback,
                             HttpStatusCode::k400BadRequest);
    SlotControlRequest request;
    request.verb = "network";
    request.emulatorId = emulator->GetId();
    for (const std::string& key : body->getMemberNames())
    {
        const Json::Value& v = (*body)[key];
        if (key == "replaceIfIncompatible" || key == "replace_if_incompatible")
        {
            request.replaceIfIncompatible = v.asBool();
            continue;
        }
        if (key == "dryRun" || key == "dry_run")
        {
            request.dryRun = v.asBool();
            continue;
        }
        if (key == "mediaDisposition" || key == "media_disposition")
        {
            request.media = v.asString();
            continue;
        }
        std::string text;
        if (v.isBool())
            text = v.asBool() ? "on" : "off";
        else if (v.isString())
            text = v.asString();
        else if (v.isIntegral())
            text = std::to_string(v.asInt64());
        else
            return ReplyNotFound(key + ": a string, number or boolean", callback, HttpStatusCode::k400BadRequest);
        request.settings.emplace_back(key, text);
    }
    emulator.reset();   // nothing here may keep the old machine alive across a restart

    const SlotControlReply reply = SlotControl::Execute(request);
    Json::Value ret = StateNodeToJson(reply.ToValue());
    if (reply.status == "accepted")
        ret["note"] = "applied at the next frame boundary (at once while paused); the devices are fitted again, so every "
                      "connection closes (remote_access alone only moves the host listeners: connections stay). "
                      "GET /state/network shows the result";
    else if (reply.status == "applied")
        ret["note"] = "the ZX-bus network cards changed: the machine was restarted with the new slot set (a new emulator "
                      "id, restart.emulatorId), the other settings were applied to it";
    auto resp = HttpResponse::newHttpJsonResponse(ret);
    resp->setStatusCode(static_cast<HttpStatusCode>(reply.httpStatus));
    addCorsHeaders(resp);
    callback(resp);
}

/// @brief GET /api/v1/emulator/{id}/rtc/cells?start=&count= - cells as the guest reads them (peeked)
void EmulatorAPI::getRtcCells(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                              const std::string& id) const
{
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    EmulatorContext* context = emulator->GetContext();

    std::string error;
    Ds12887* chip = RtcAccess::Find(context, &error);
    if (!chip)
        return ReplyNotFound(error, callback);

    unsigned start = 0;
    unsigned count = 0;
    const std::string startText = req->getParameter("start");
    const std::string countText = req->getParameter("count");
    if ((!startText.empty() && !ParseRtcNumber(Json::Value(startText), 255, start)) ||
        (!countText.empty() && !ParseRtcNumber(Json::Value(countText), 256, count)))
        return ReplyNotFound("start and count must be numbers (decimal or 0x hex)", callback,
                             HttpStatusCode::k400BadRequest);
    if (countText.empty())
    {
        // Default: from start to the last cell
        const unsigned cells = static_cast<unsigned>(chip->GetCellCount());
        count = start < cells ? cells - start : 1;
    }

    std::vector<uint8_t> bytes;
    if (!RtcAccess::Read(context, start, count, bytes, error))
        return ReplyRtcError(context, error, callback);

    auto resp = HttpResponse::newHttpJsonResponse(CellsJson(start, bytes));
    addCorsHeaders(resp);
    callback(resp);
}

/// @brief POST /api/v1/emulator/{id}/rtc/cells {"start": n, "bytes": [..]} - write like the guest
void EmulatorAPI::postRtcCells(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                               const std::string& id) const
{
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    EmulatorContext* context = emulator->GetContext();

    auto body = req->getJsonObject();
    unsigned start = 0;
    if (!body || !body->isMember("start") || !body->isMember("bytes") || !(*body)["bytes"].isArray() ||
        !ParseRtcNumber((*body)["start"], 255, start))
        return ReplyNotFound("Body must be {\"start\": <cell>, \"bytes\": [<byte>, ...]}", callback,
                             HttpStatusCode::k400BadRequest);

    std::vector<uint8_t> bytes;
    for (const Json::Value& item : (*body)["bytes"])
    {
        unsigned value = 0;
        if (!ParseRtcNumber(item, 255, value))
            return ReplyNotFound("Every byte must be 0-255 (decimal or 0x hex)", callback,
                                 HttpStatusCode::k400BadRequest);
        bytes.push_back(static_cast<uint8_t>(value));
    }

    std::string error;
    if (!RtcAccess::Write(context, start, bytes, "WebAPI rtc write", error))
        return ReplyRtcError(context, error, callback);

    std::vector<uint8_t> after;
    RtcAccess::Read(context, start, static_cast<unsigned>(bytes.size()), after, error);
    Json::Value ret = CellsJson(start, after);
    ret["success"] = true;
    auto resp = HttpResponse::newHttpJsonResponse(ret);
    addCorsHeaders(resp);
    callback(resp);
}

/// endregion </CMOS clock>

/// region <ISA slots>

/// @brief GET /api/v1/emulator/{id}/state/isa - the ISA slots (DeviceState::Isa); 404 on a machine without them
void EmulatorAPI::getStateIsa(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                              const std::string& id) const
{
    (void)req;
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    ReplyState(DeviceState::Isa(emulator->GetContext()), callback);
}

void EmulatorAPI::getStateIsaActive(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback) const
{
    auto emulator = getEmulatorWithGlobalSelection();
    if (!emulator)
    {
        const size_t count = EmulatorManager::GetInstance()->GetEmulatorIds().size();
        return ReplyNotFound(MultipleEmulatorsMessage(count, "/api/v1/emulator/{id}/state/isa"), callback,
                             count == 0 ? HttpStatusCode::k404NotFound : HttpStatusCode::k400BadRequest);
    }
    getStateIsa(req, std::move(callback), emulator->GetId());
}

/// @brief POST /api/v1/emulator/{id}/control/isa - one ISA cycle or a RESET pulse (IsaAccess::Execute):
/// {"action": "io_read" | "io_write" | "io_peek" | "mem_read" | "mem_write" | "mem_peek" | "reset" | "latch",
///  "slot": 1 | 2, "address": "#30A" | 778, "value": "#21" | 33}
void EmulatorAPI::postControlIsa(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                                 const std::string& id) const
{
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    auto body = req->getJsonObject();
    if (!body || !body->isObject() || !body->isMember("action"))
        return ReplyNotFound("Body must be {\"action\": \"io_read\", \"slot\": 2, \"address\": \"#30A\"}", callback,
                             HttpStatusCode::k400BadRequest);
    auto number = [](const Json::Value& v, uint32_t& out) {
        if (v.isIntegral())
        {
            if (v.asInt64() < 0)
                return false;
            out = static_cast<uint32_t>(v.asUInt64());
            return true;
        }
        return v.isString() && IsaAccess::ParseAddress(v.asString(), out);
    };
    uint32_t address = 0;
    uint32_t value = 0;
    int slot = 0;
    if (body->isMember("slot"))
        slot = (*body)["slot"].isIntegral() ? (*body)["slot"].asInt() : std::atoi((*body)["slot"].asString().c_str());
    if (body->isMember("address") && !number((*body)["address"], address))
        return ReplyNotFound("address: a number or \"#..\" / \"0x..\" text", callback, HttpStatusCode::k400BadRequest);
    if (body->isMember("value") && (!number((*body)["value"], value) || value > 0xFF))
        return ReplyNotFound("value: 0..255", callback, HttpStatusCode::k400BadRequest);

    StateNode result;
    std::string error;
    if (!IsaAccess::Execute(emulator->GetContext(), (*body)["action"].asString(), slot, address,
                            body->isMember("value") ? static_cast<int>(value) : -1, "WebAPI control/isa", result, error))
    {
        const bool noSlots = IsaAccess::Find(emulator->GetContext()) == nullptr;
        return ReplyNotFound(error, callback, noSlots ? HttpStatusCode::k404NotFound : HttpStatusCode::k400BadRequest);
    }
    Json::Value ret = StateNodeToJson(result);
    ret["success"] = true;
    auto resp = HttpResponse::newHttpJsonResponse(ret);
    addCorsHeaders(resp);
    callback(resp);
}

/// @brief GET /api/v1/emulator/{id}/state/isa/journal?last=N - the ISA access journal (DeviceState::IsaJournal)
void EmulatorAPI::getStateIsaJournal(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                                     const std::string& id) const
{
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    const std::string last = req->getParameter("last");
    const unsigned count = last.empty() ? 64u : static_cast<unsigned>(std::strtoul(last.c_str(), nullptr, 10));
    ReplyState(DeviceState::IsaJournal(emulator->GetContext(), count), callback);
}

/// @brief GET /api/v1/emulator/{id}/network/frames?link=isa2.eth&last=N&format=json|pcap - the gateway's capture
void EmulatorAPI::getNetworkFrames(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                                   const std::string& id) const
{
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    const std::string link = req->getParameter("link");
    if (req->getParameter("format") == "pcap")
    {
        std::vector<uint8_t> pcap;
        std::string error;
        if (!EthernetAccess::Pcap(emulator->GetContext(), link, pcap, error))
            return ReplyNotFound(error, callback);
        auto resp = HttpResponse::newHttpResponse();
        resp->setContentTypeString("application/vnd.tcpdump.pcap");
        resp->setBody(std::string(pcap.begin(), pcap.end()));
        resp->addHeader("Content-Disposition", "attachment; filename=\"frames.pcap\"");
        addCorsHeaders(resp);
        return callback(resp);
    }
    const std::string last = req->getParameter("last");
    ReplyState(EthernetAccess::Frames(emulator->GetContext(), link,
                                      last.empty() ? 64u : static_cast<unsigned>(std::strtoul(last.c_str(), nullptr, 10))),
               callback);
}

/// @brief GET /api/v1/emulator/{id}/network/adapters - the host adapters for the bridge (core EthernetAccess::Adapters)
void EmulatorAPI::getNetworkAdapters(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                                     const std::string& id) const
{
    (void)req;
    if (!getEmulatorByIdOrIndex(id))
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    ReplyState(EthernetAccess::Adapters(), callback);
}

/// @brief GET /api/v1/emulator/{id}/network/traffic - the traffic tap's ring (core TrafficAccess, network #91)
void EmulatorAPI::getNetworkTraffic(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                                    const std::string& id) const
{
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    TrafficAccess::Query query;
    const std::string since = req->getParameter("since");
    const std::string last = req->getParameter("last");
    query.since = since.empty() ? 0 : std::strtoull(since.c_str(), nullptr, 10);
    query.last = last.empty() ? 64u : static_cast<unsigned>(std::strtoul(last.c_str(), nullptr, 10));
    query.adapter = req->getParameter("adapter");
    query.kind = req->getParameter("kind");
    if (req->getParameter("format") == "pcapng")
    {
        std::vector<uint8_t> file;
        std::string error;
        if (!TrafficAccess::Pcapng(emulator->GetContext(), query, file, error))
            return ReplyNotFound(error, callback);
        auto resp = HttpResponse::newHttpResponse();
        resp->setContentTypeString("application/x-pcapng");
        resp->setBody(std::string(file.begin(), file.end()));
        resp->addHeader("Content-Disposition", "attachment; filename=\"traffic.pcapng\"");
        addCorsHeaders(resp);
        return callback(resp);
    }
    ReplyState(TrafficAccess::Records(emulator->GetContext(), query), callback);
}

/// @brief POST /api/v1/emulator/{id}/network/traffic {action, path, ring_bytes}
void EmulatorAPI::postNetworkTraffic(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                                     const std::string& id) const
{
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    auto body = req->getJsonObject();
    if (!body || !body->isMember("action"))
        return ReplyNotFound("Body: {\"action\": \"clear\" | \"start\" | \"stop\" | \"ring\", \"path\", \"ring_bytes\"}", callback,
                             HttpStatusCode::k400BadRequest);
    std::string error;
    const std::string action = (*body)["action"].asString();
    const std::string path = body->isMember("path") ? (*body)["path"].asString() : std::string();
    // ring: ring_bytes; stream: port
    const uint64_t ringBytes = body->isMember("ring_bytes") ? (*body)["ring_bytes"].asUInt64()
                               : body->isMember("port")     ? (*body)["port"].asUInt64()
                                                            : 0;
    if (!TrafficAccess::Control(emulator->GetContext(), action, path, ringBytes, error))
        return ReplyNotFound(error, callback, HttpStatusCode::k400BadRequest);
    TrafficAccess::Query query;
    query.last = 0;
    StateNode reply = TrafficAccess::Records(emulator->GetContext(), query);
    StateNode ok = StateNode::Object();
    ok["ok"] = true;
    ok["tap"] = *reply.find("tap");
    ok["stream"] = *reply.find("stream");
    ReplyState(ok, callback);
}

/// @brief POST /api/v1/emulator/{id}/network/frame {"link": "isa2.eth", "hex": "..."} - a frame towards a card
void EmulatorAPI::postNetworkFrame(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                                   const std::string& id) const
{
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
        return ReplyNotFound("Emulator not found with ID: " + id, callback);
    auto body = req->getJsonObject();
    if (!body || !body->isMember("link") || !body->isMember("hex"))
        return ReplyNotFound("Body must be {\"link\": \"isa2.eth\", \"hex\": \"FFFFFFFFFFFF...\"}", callback,
                             HttpStatusCode::k400BadRequest);
    std::string error;
    if (!EthernetAccess::Inject(emulator->GetContext(), (*body)["link"].asString(), (*body)["hex"].asString(),
                                "WebAPI network frame", error))
        return ReplyNotFound(error, callback, HttpStatusCode::k400BadRequest);
    Json::Value ret;
    ret["success"] = true;
    ret["note"] = "queued: offered to the card at the next frame boundary";
    auto resp = HttpResponse::newHttpJsonResponse(ret);
    addCorsHeaders(resp);
    callback(resp);
}

/// endregion </ISA slots>

}  // namespace v1
}  // namespace api
