// OpenAPI Specification Handler
// Extracted from emulator_api.cpp - 2026-01-08
// Split into modular .inc files - 2026-02-07

#include <drogon/HttpResponse.h>
#include <initializer_list>
#include <json/json.h>
#include <string>

#include "emulator_api.h"

#include <emulator/io/ide/cdaudiocontrol.h>
#include <emulator/media/mediacontrol.h>
#include <emulator/slots/slotmatrix.h>

using namespace drogon;
using namespace api::v1;

namespace api
{
namespace v1
{

// Helper function defined in emulator_api.cpp
void addCorsHeaders(drogon::HttpResponsePtr& resp);

namespace
{

void buildPaths(Json::Value& paths)
{
#include "openapi/openapi_interpreter.inc"
#include "openapi/openapi_lifecycle.inc"
#include "openapi/openapi_operations.inc"
#include "openapi/openapi_tape_disk.inc"
#include "openapi/openapi_media.inc"
#include "openapi/openapi_slots.inc"
#include "openapi/openapi_history.inc"
#include "openapi/openapi_controllers.inc"
#include "openapi/openapi_signature.inc"
#include "openapi/openapi_streamdeck.inc"
#include "openapi/openapi_gui.inc"
#include "openapi/openapi_monitoring.inc"
#include "openapi/openapi_snapshot.inc"
#include "openapi/openapi_rzx.inc"
#include "openapi/openapi_capture.inc"
#include "openapi/openapi_basic.inc"
#include "openapi/openapi_keyboard.inc"
#include "openapi/openapi_mouse.inc"
#include "openapi/openapi_joystick.inc"
#include "openapi/openapi_settings.inc"
#include "openapi/openapi_features.inc"
#include "openapi/openapi_state.inc"
#include "openapi/openapi_next.inc"
#include "openapi/openapi_cdaudio.inc"
#include "openapi/openapi_memoryregion.inc"
#include "openapi/openapi_moonsound.inc"
#include "openapi/openapi_multisound.inc"
#include "openapi/openapi_rtc.inc"
#include "openapi/openapi_execution.inc"
#include "openapi/openapi_session.inc"
#include "openapi/openapi_companion.inc"
#include "openapi/openapi_profi.inc"
#include "openapi/openapi_isa.inc"
#include "openapi/openapi_network.inc"
#include "openapi/openapi_gsporttrace.inc"
#include "openapi/openapi_gsanalysis.inc"
#include "openapi/openapi_ports.inc"
#include "openapi/openapi_analyzers.inc"
#include "openapi/openapi_analysis.inc"
#include "openapi/openapi_analysislayers.inc"
#include "openapi/openapi_cpuprofile.inc"
#include "openapi/openapi_invariants.inc"
#include "openapi/openapi_peephole.inc"
#include "openapi/openapi_irq.inc"
#include "openapi/openapi_waits.inc"
#include "openapi/openapi_video.inc"
#include "openapi/openapi_temporal.inc"
#include "openapi/openapi_window.inc"
#include "openapi/openapi_stepping.inc"
#include "openapi/openapi_pace.inc"
#include "openapi/openapi_breakpoints.inc"
#include "openapi/openapi_callbacks.inc"
#include "openapi/openapi_watches.inc"
#include "openapi/openapi_markup.inc"
#include "openapi/openapi_debug.inc"
#include "openapi/openapi_labels.inc"
#include "openapi/openapi_symbols.inc"
#include "openapi/openapi_asm.inc"
#include "openapi/openapi_assembly.inc"
#include "openapi/openapi_profiler.inc"
#include "openapi/openapi_porttrace.inc"
#include "openapi/openapi_vdac2.inc"
#include "openapi/openapi_vdac4.inc"
#include "openapi/openapi_bus.inc"
#include "openapi/openapi_ttd.inc"
#include "openapi/openapi_ttdfile.inc"
#include "openapi/openapi_machine.inc"
#include "openapi/openapi_jobs.inc"
}

void buildSchemas(Json::Value& schemas)
{
#include "openapi/openapi_schemas.inc"
#include "openapi/openapi_media_schemas.inc"
#include "openapi/openapi_slots_schemas.inc"
#include "openapi/openapi_joystick_schemas.inc"
#include "openapi/openapi_next_schemas.inc"
#include "openapi/openapi_ttdfile_schemas.inc"
#include "openapi/openapi_temporal_schemas.inc"
#include "openapi/openapi_window_schemas.inc"
#include "openapi/openapi_operations_schemas.inc"
#include "openapi/openapi_jobs_schemas.inc"
}

}  // namespace

/// @brief GET /api/v1/openapi.json
/// @brief OpenAPI 3.0 specification
///
/// IMPORTANT: This OpenAPI specification is MANUALLY MAINTAINED and NOT auto-generated.
/// Any changes to API endpoints, parameters, or responses MUST be manually reflected here.
/// Failure to update this specification will result in documentation being out of sync
/// with the actual API implementation.
void EmulatorAPI::getOpenAPISpec(const HttpRequestPtr& /*req*/,
                                 std::function<void(const HttpResponsePtr&)>&& callback) const
{
    Json::Value spec;

    // OpenAPI version and info
    spec["openapi"] = "3.0.0";
    spec["info"]["title"] = "Unreal Speccy Emulator API";
    spec["info"]["description"] = "REST API for controlling and inspecting ZX Spectrum emulator instances";
    spec["info"]["version"] = "1.0.0";

    // Servers
    Json::Value servers(Json::arrayValue);
    Json::Value server;
    server["url"] = "http://localhost:8090";
    server["description"] = "Local development server";
    servers.append(server);
    spec["servers"] = servers;

    // Tags - defines the order of tag groups in Swagger UI
    Json::Value tags(Json::arrayValue);
    Json::Value tagEmulatorMgmt;
    tagEmulatorMgmt["name"] = "Emulator Management";
    tagEmulatorMgmt["description"] = "Emulator lifecycle and information";
    tags.append(tagEmulatorMgmt);
    Json::Value tagEmulatorCtrl;
    tagEmulatorCtrl["name"] = "Emulator Control";
    tagEmulatorCtrl["description"] = "Control emulator execution state";
    tags.append(tagEmulatorCtrl);
    Json::Value tagSettings;
    tagSettings["name"] = "Settings Management";
    tagSettings["description"] = "Emulator configuration and settings";
    tags.append(tagSettings);
    Json::Value tagFeatures;
    tagFeatures["name"] = "Feature Management";
    tagFeatures["description"] = "Runtime feature control";
    tags.append(tagFeatures);
    Json::Value tagTapeCtrl;
    tagTapeCtrl["name"] = "Tape Control";
    tagTapeCtrl["description"] = "Tape image control and playback";
    tags.append(tagTapeCtrl);
    Json::Value tagDiskCtrl;
    tagDiskCtrl["name"] = "Disk Control";
    tagDiskCtrl["description"] = "Disk image management";
    tags.append(tagDiskCtrl);
    Json::Value tagMedia;
    tagMedia["name"] = "Media";
    tagMedia["description"] = "Every media slot of the machine: insert, eject, swap, save, export (media-control-design.md)";
    tags.append(tagMedia);
    Json::Value tagSlots;
    tagSlots["name"] = "Slots";
    tagSlots["description"] = "ZX-bus slots: buses, slots, cards; plug / remove / options applied by a machine restart";
    tags.append(tagSlots);
    Json::Value tagDiskInsp;
    tagDiskInsp["name"] = "Disk Inspection";
    tagDiskInsp["description"] = "Low-level disk data inspection";
    tags.append(tagDiskInsp);
    Json::Value tagSnapshotCtrl;
    tagSnapshotCtrl["name"] = "Snapshot Control";
    tagSnapshotCtrl["description"] = "Snapshot file loading and status";
    tags.append(tagSnapshotCtrl);
    Json::Value tagCapture;
    tagCapture["name"] = "Capture";
    tagCapture["description"] = "Screen capture and OCR";
    tags.append(tagCapture);
    Json::Value tagBasicCtrl;
    tagBasicCtrl["name"] = "BASIC Control";
    tagBasicCtrl["description"] = "BASIC program manipulation";
    tags.append(tagBasicCtrl);
    Json::Value tagKeyboard;
    tagKeyboard["name"] = "Keyboard Injection";
    tagKeyboard["description"] = "Keyboard input simulation";
    tags.append(tagKeyboard);
    Json::Value tagMouse;
    tagMouse["name"] = "Mouse Injection";
    tagMouse["description"] = "Kempston mouse input simulation";
    tags.append(tagMouse);
    Json::Value tagJoystick;
    tagJoystick["name"] = "Joystick Injection";
    tagJoystick["description"] = "Kempston joystick input simulation";
    tags.append(tagJoystick);
    Json::Value tagMemState;
    tagMemState["name"] = "Memory State";
    tagMemState["description"] = "Memory inspection (RAM/ROM)";
    tags.append(tagMemState);
    Json::Value tagScreenState;
    tagScreenState["name"] = "Screen State";
    tagScreenState["description"] = "Screen/video state inspection";
    tags.append(tagScreenState);
    Json::Value tagAudioState;
    tagAudioState["name"] = "Audio State";
    tagAudioState["description"] = "Audio hardware state";
    tags.append(tagAudioState);
    Json::Value tagAnalyzer;
    tagAnalyzer["name"] = "Analyzer Management";
    tagAnalyzer["description"] = "Control analyzer modules";
    tags.append(tagAnalyzer);
    Json::Value tagDebug;
    tagDebug["name"] = "Debug Commands";
    tagDebug["description"] = "Breakpoints, registers, and debugging";
    tags.append(tagDebug);
    Json::Value tagSymbols;
    tagSymbols["name"] = "Symbols";
    tagSymbols["description"] = "Symbol files in every format, symbol sets and their priorities (unreal-asm symbol module)";
    tags.append(tagSymbols);
    Json::Value tagAsm;
    tagAsm["name"] = "Assembler Sources";
    tagAsm["description"] = "Sources of ZX Spectrum assemblers: decode, encode, convert between dialects, the files of a disk (unreal-asm)";
    tags.append(tagAsm);
    Json::Value tagMemProfiler;
    tagMemProfiler["name"] = "Memory Profiler";
    tagMemProfiler["description"] = "Track memory access patterns";
    tags.append(tagMemProfiler);
    Json::Value tagCallTrace;
    tagCallTrace["name"] = "Call Trace Profiler";
    tagCallTrace["description"] = "Track CALL/RET/JP/JR/RST events";
    tags.append(tagCallTrace);
    Json::Value tagOpcodeProfiler;
    tagOpcodeProfiler["name"] = "Opcode Profiler";
    tagOpcodeProfiler["description"] = "Z80 opcode execution profiling";
    tags.append(tagOpcodeProfiler);
    Json::Value tagUnifiedProfiler;
    tagUnifiedProfiler["name"] = "Unified Profiler";
    tagUnifiedProfiler["description"] = "Control all profilers simultaneously";
    tags.append(tagUnifiedProfiler);
    Json::Value tagInterpreter;
    tagInterpreter["name"] = "Interpreter Control";
    tagInterpreter["description"] = "Python and Lua interpreter management";
    tags.append(tagInterpreter);
    Json::Value tagRzx;
    tagRzx["name"] = "RZX Playback";
    tagRzx["description"] = "Play RZX input recordings: every IN and interrupt follows the recording";
    tags.append(tagRzx);
    Json::Value tagTTD;
    tagTTD["name"] = "Time-Travel Debug";
    tagTTD["description"] =
        "Time-Travel Debug recorder control — start/stop recording, seek, step, "
        "resume, and inspect external-event markers (parent TDD §10.4)";
    tags.append(tagTTD);
    Json::Value tagJobs;
    tagJobs["name"] = "Jobs";
    tagJobs["description"] = "Long verbs run as jobs: async=true, list, long-poll, cancel (PLAN #122 S2)";
    tags.append(tagJobs);
    Json::Value tagCompanions;
    tagCompanions["name"] = "Companions";
    tagCompanions["description"] =
        "Companion clients: paired devices acting as the user's hands. With Authorization: Bearer <token> their "
        "changes open no session (no remote control at the GUI, no lock), within the scopes the user granted";
    tags.append(tagCompanions);

    spec["tags"] = tags;

    // Paths - split into domain-specific includes
    Json::Value paths;
    buildPaths(paths);
    spec["paths"] = paths;

    // Components/Schemas
    Json::Value schemas;
    buildSchemas(schemas);
    spec["components"]["schemas"] = schemas;
    spec["components"]["securitySchemes"]["companionBearer"]["type"] = "http";
    spec["components"]["securitySchemes"]["companionBearer"]["scheme"] = "bearer";
    spec["components"]["securitySchemes"]["companionBearer"]["description"] =
        "A companion token (unc_...), issued once at pairing or set in UNREAL_COMPANION_TOKENS";

    auto resp = HttpResponse::newHttpJsonResponse(spec);
    addCorsHeaders(resp);
    callback(resp);
}

}  // namespace v1
}  // namespace api
