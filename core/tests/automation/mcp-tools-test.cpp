/// @file mcp-tools-test.cpp
/// @brief Unit tests for the MCP smart tools' action→endpoint mapping (M9).
///
/// Each tool is driven through a synchronous FakeApiCaller that records every
/// HTTP call, so the tests assert exactly which WebAPI endpoint each action
/// hits and with which body. Covered:
///   - emulator_manage action routing (list/status/start/destroy/create/reset soft and hard)
///   - load_software extension detection (.sna/.tap+.play/.trd+drive) and rejects
///   - control_execution step/run_frames/breakpoint mapping and body fields
///   - inspect_state aspect fan-out (machine+registers hit two endpoints)
///   - type_input → /keyboard/type body
///   - mouse_input move/status routing, click pre-move sequencing, missing-arg rejects
///   - Phase-2 tools spot checks (assemble, frame_cost, labels, screen digest)
///   - time_travel: every TTD action's route + body, pre-call validation,
///     summaries (barriers, 409-while-recording remedy); inspect_state 'ttd'
///   - TargetResolver: 0 instances auto-creates, 1 uses it, >1 refuses
///   - dual content shape for a forwarded result

#include <gtest/gtest.h>

#include <json/json.h>

#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "debugger/plan/plan.h"
#include "mcp-tool-utils.h"
#include "mcp-tools.h"
#include "target-resolver.h"

namespace
{

class FakeApiCaller : public mcp::IApiCaller
{
public:
    struct RecordedCall
    {
        std::string method;
        std::string path;
        Json::Value body;
    };

    std::map<std::string, std::pair<int, Json::Value>> routes;
    std::pair<int, Json::Value> fallback{200, Json::Value()};
    std::vector<RecordedCall> calls;

    void Call(const std::string& method, const std::string& path, const Json::Value* body,
              ApiCallback callback) override
    {
        calls.push_back({method, path, body ? *body : Json::Value()});
        auto it = routes.find(method + " " + path);
        if (it != routes.end())
        {
            callback(it->second.first, it->second.second);
        }
        else
        {
            callback(fallback.first, fallback.second);
        }
    }

    void CallRaw(const std::string& method, const std::string& path, const std::vector<uint8_t>& body,
                 const std::map<std::string, std::string>& headers, ApiCallback callback) override
    {
        // Raw uploads are not exercised by the tool tests - record and
        // answer from the same scripted routes as Call
        (void)body;
        (void)headers;
        calls.push_back({method, path, Json::Value()});
        auto it = routes.find(method + " " + path);
        if (it != routes.end())
        {
            callback(it->second.first, it->second.second);
        }
        else
        {
            callback(fallback.first, fallback.second);
        }
    }

    bool Saw(const std::string& method, const std::string& path) const
    {
        for (const auto& call : calls)
        {
            if (call.method == method && call.path == path)
            {
                return true;
            }
        }
        return false;
    }

    const RecordedCall* Last(const std::string& method, const std::string& path) const
    {
        for (auto it = calls.rbegin(); it != calls.rend(); ++it)
        {
            if (it->method == method && it->path == path)
            {
                return &*it;
            }
        }
        return nullptr;
    }
};

mcp::ToolResult RunTool(mcp::ToolRegistry& registry, const std::string& name, Json::Value args, mcp::IApiCaller& caller,
                        const mcp::ProgressFn& progress = mcp::ProgressFn())
{
    const mcp::ToolDefinition* tool = registry.Find(name);
    if (!tool)
    {
        return mcp::ToolResult::Error("tool not registered: " + name);
    }
    const mcp::ProgressFn progressSink = progress ? progress : mcp::ProgressFn([](double, double, const std::string&) {});
    mcp::ToolResult result;
    tool->handler(args, caller, [&result](mcp::ToolResult value) { result = std::move(value); }, progressSink);
    return result;
}

Json::Value EmulatorList(const std::vector<std::string>& ids)
{
    Json::Value emulators(Json::arrayValue);
    for (const auto& id : ids)
    {
        Json::Value emulator;
        emulator["id"] = id;
        emulator["state"] = "paused";
        emulators.append(emulator);
    }
    Json::Value body;
    body["emulators"] = emulators;
    return body;
}

class McpTools_Test : public ::testing::Test
{
protected:
    void SetUp() override
    {
        _caller = std::make_shared<FakeApiCaller>();
        _registry = mcp::BuildFullRegistry(_caller);

        // Default: exactly one emulator → target:"auto" resolves to emu-1
        _caller->routes["GET /api/v1/emulator"] = {200, EmulatorList({"emu-1"})};
    }

    std::shared_ptr<FakeApiCaller> _caller;
    std::unique_ptr<mcp::ToolRegistry> _registry;
};

} // namespace

// ===========================================================================
// emulator_manage
// ===========================================================================

TEST_F(McpTools_Test, EmulatorManage_List_GetsInstanceCollection)
{
    Json::Value args;
    args["action"] = "list";
    mcp::ToolResult result = RunTool(*_registry, "emulator_manage", args, *_caller);

    ASSERT_FALSE(result.isError);
    EXPECT_TRUE(_caller->Saw("GET", "/api/v1/emulator"));
    // Dual content: human text plus machine payload
    EXPECT_FALSE(result.text.empty());
    EXPECT_TRUE(result.structured.isObject());
}

TEST_F(McpTools_Test, EmulatorManage_Status_UsesResolvedId)
{
    _caller->routes["GET /api/v1/emulator/emu-1"] = {200, Json::Value(Json::objectValue)};

    Json::Value args;
    args["action"] = "status";
    RunTool(*_registry, "emulator_manage", args, *_caller);

    EXPECT_TRUE(_caller->Saw("GET", "/api/v1/emulator/emu-1"));
}

TEST_F(McpTools_Test, EmulatorManage_StartStopDestroy_VerbAndPath)
{
    _caller->routes["POST /api/v1/emulator/emu-1/start"] = {200, Json::Value(Json::objectValue)};

    Json::Value args;
    args["action"] = "start";
    RunTool(*_registry, "emulator_manage", args, *_caller);
    EXPECT_TRUE(_caller->Saw("POST", "/api/v1/emulator/emu-1/start"));

    args["action"] = "destroy";
    _caller->routes["DELETE /api/v1/emulator/emu-1"] = {200, Json::Value(Json::objectValue)};
    RunTool(*_registry, "emulator_manage", args, *_caller);
    EXPECT_TRUE(_caller->Saw("DELETE", "/api/v1/emulator/emu-1"));
}

TEST_F(McpTools_Test, EmulatorManage_Reset_SoftByDefault_HardOnRequest)
{
    _caller->routes["POST /api/v1/emulator/emu-1/reset"] = {200, Json::Value(Json::objectValue)};

    Json::Value args;
    args["action"] = "reset";
    mcp::ToolResult soft = RunTool(*_registry, "emulator_manage", args, *_caller);
    ASSERT_FALSE(soft.isError);
    const auto* call = _caller->Last("POST", "/api/v1/emulator/emu-1/reset");
    ASSERT_NE(call, nullptr);
    EXPECT_FALSE(call->body["hard"].asBool());   // the reset button
    EXPECT_NE(soft.text.find("Soft reset"), std::string::npos) << soft.text;

    args["hard"] = true;
    mcp::ToolResult hard = RunTool(*_registry, "emulator_manage", args, *_caller);
    ASSERT_FALSE(hard.isError);
    call = _caller->Last("POST", "/api/v1/emulator/emu-1/reset");
    ASSERT_NE(call, nullptr);
    EXPECT_TRUE(call->body["hard"].asBool());    // a power cycle
    EXPECT_NE(hard.text.find("Hard reset"), std::string::npos) << hard.text;
}

TEST_F(McpTools_Test, EmulatorManage_CreateZXPoly_PostsTheWebApiZXPolyRequest)
{
    Json::Value response;
    response["id"] = "poly-master";
    _caller->routes["POST /api/v1/emulator/start"] = {201, response};

    Json::Value args;
    args["action"] = "create";
    args["zxpoly"] = true;
    args["zxpoly_file"] = "/games/Alien8.zxp";
    mcp::ToolResult result = RunTool(*_registry, "emulator_manage", args, *_caller);

    ASSERT_FALSE(result.isError);
    const auto* call = _caller->Last("POST", "/api/v1/emulator/start");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["model"].asString(), "PENTAGON");    // ZX-Poly default machine
    EXPECT_EQ(call->body["zxpoly"]["file"].asString(), "/games/Alien8.zxp");
}

TEST_F(McpTools_Test, EmulatorManage_CreateAndSwitchModel_ForwardRamPowerOn)
{
    Json::Value response;
    response["id"] = "emu-2";
    _caller->routes["POST /api/v1/emulator/start"] = {201, response};
    _caller->routes["POST /api/v1/emulator/emu-1/model"] = {200, response};

    Json::Value create;
    create["action"] = "create";
    create["model"] = "PENTAGON";
    create["ram_power_on"] = "zero";
    ASSERT_FALSE(RunTool(*_registry, "emulator_manage", create, *_caller).isError);
    const auto* created = _caller->Last("POST", "/api/v1/emulator/start");
    ASSERT_NE(created, nullptr);
    EXPECT_EQ(created->body["ram_power_on"].asString(), "zero");

    Json::Value switchModel;
    switchModel["action"] = "switch_model";
    switchModel["model"] = "48K";
    switchModel["ram_power_on"] = "random";
    RunTool(*_registry, "emulator_manage", switchModel, *_caller);
    const auto* switched = _caller->Last("POST", "/api/v1/emulator/emu-1/model");
    ASSERT_NE(switched, nullptr);
    EXPECT_EQ(switched->body["ram_power_on"].asString(), "random");
}

TEST_F(McpTools_Test, EmulatorManage_Operations_GetsTheLogWithOneLinePerOperation)
{
    Json::Value body;
    body["mode"] = "recording";
    body["last_seq"] = 7;
    body["capacity"] = 1024;
    Json::Value refused;
    refused["seq"] = 7;
    refused["frame"] = 120;
    refused["kind"] = "media-insert";
    refused["summary"] = "tape game.tzx";
    refused["status"] = "refused";
    refused["mode"] = "recording";
    refused["source"] = "webapi";
    refused["effect"] = "none";
    refused["detail"] = "Cannot insert a tape while TTD is recording";
    body["entries"].append(refused);
    _caller->routes["GET /api/v1/emulator/emu-1/operations?since=0&limit=20"] = {200, body};

    Json::Value args;
    args["action"] = "operations";
    mcp::ToolResult result = RunTool(*_registry, "emulator_manage", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("Operations of emu-1 (mode recording, last #7):"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("#7 frame 120 media-insert tape game.tzx refused [recording, webapi] - Cannot insert a "
                               "tape while TTD is recording"),
              std::string::npos)
        << result.text;
    EXPECT_EQ(result.structured["entries"][0]["kind"].asString(), "media-insert");
}

TEST_F(McpTools_Test, EmulatorManage_Operations_PassesSinceAndLimit)
{
    Json::Value body;
    body["mode"] = "live";
    body["last_seq"] = 42;
    body["entries"] = Json::Value(Json::arrayValue);
    _caller->routes["GET /api/v1/emulator/emu-1/operations?since=40&limit=0"] = {200, body};

    Json::Value args;
    args["action"] = "operations";
    args["since"] = 40;
    args["limit"] = 0;
    mcp::ToolResult result = RunTool(*_registry, "emulator_manage", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_TRUE(_caller->Saw("GET", "/api/v1/emulator/emu-1/operations?since=40&limit=0"));
    EXPECT_NE(result.text.find("last #42): none"), std::string::npos) << result.text;
}

TEST_F(McpTools_Test, EmulatorManage_ZXPolyStatus_GetsGroupEndpoint)
{
    _caller->routes["GET /api/v1/emulator/emu-1/zxpoly"] = {200, Json::Value(Json::objectValue)};

    Json::Value args;
    args["action"] = "zxpoly_status";
    RunTool(*_registry, "emulator_manage", args, *_caller);

    EXPECT_TRUE(_caller->Saw("GET", "/api/v1/emulator/emu-1/zxpoly"));
}

TEST_F(McpTools_Test, EmulatorManage_GsByteActions_PostControlAudioGsWithValue)
{
    Json::Value response;
    response["action"] = "send_command";
    _caller->routes["POST /api/v1/emulator/emu-1/control/audio/gs"] = {200, response};

    Json::Value args;
    args["action"] = "gs_send_command";
    args["value"] = 0x36;
    mcp::ToolResult result = RunTool(*_registry, "emulator_manage", args, *_caller);

    ASSERT_FALSE(result.isError);
    const auto* call = _caller->Last("POST", "/api/v1/emulator/emu-1/control/audio/gs");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["action"].asString(), "send_command");
    EXPECT_EQ(call->body["value"].asInt(), 0x36);
}

TEST_F(McpTools_Test, EmulatorManage_GsSendCommand_MissingValueIsError)
{
    Json::Value args;
    args["action"] = "gs_send_command";
    mcp::ToolResult result = RunTool(*_registry, "emulator_manage", args, *_caller);

    EXPECT_TRUE(result.isError);
    EXPECT_FALSE(_caller->Saw("POST", "/api/v1/emulator/emu-1/control/audio/gs"));
}

TEST_F(McpTools_Test, EmulatorManage_GsSwitchPersonality_PostsPersonalityBody)
{
    // Q10: the switch is a slot replace applied by a restart; the reply is SlotControl's
    Json::Value response;
    response["ok"] = true;
    response["status"] = "applied";
    response["action"] = "switch_personality";
    response["personality"] = "lw";
    response["plan"]["lines"].append("plug gs-lw -> zxbus.1: allowed, fit real");
    response["restart"]["restarted"] = true;
    response["restart"]["previousEmulatorId"] = "emu-1";
    response["restart"]["emulatorId"] = "emu-2";
    _caller->routes["POST /api/v1/emulator/emu-1/control/audio/gs"] = {200, response};

    Json::Value args;
    args["action"] = "gs_switch_personality";
    args["personality"] = "lw";
    args["dry_run"] = false;
    mcp::ToolResult result = RunTool(*_registry, "emulator_manage", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    const auto* call = _caller->Last("POST", "/api/v1/emulator/emu-1/control/audio/gs");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["action"].asString(), "switch_personality");
    EXPECT_EQ(call->body["personality"].asString(), "lw");
    EXPECT_FALSE(call->body["dryRun"].asBool());
    // The summary names the plan and the new machine
    EXPECT_NE(result.text.find("plug gs-lw -> zxbus.1"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("restarted: emulator emu-1 -> emu-2"), std::string::npos) << result.text;
}

TEST_F(McpTools_Test, EmulatorManage_GsSwitchPersonality_MissingPersonalityIsError)
{
    Json::Value args;
    args["action"] = "gs_switch_personality";
    mcp::ToolResult result = RunTool(*_registry, "emulator_manage", args, *_caller);

    EXPECT_TRUE(result.isError);
    EXPECT_FALSE(_caller->Saw("POST", "/api/v1/emulator/emu-1/control/audio/gs"));
}

TEST_F(McpTools_Test, EmulatorManage_GsDumpModule_PostsOptionalPathBody)
{
    Json::Value response;
    response["action"] = "dump_module";
    response["path"] = "/tmp/mine.mod";
    response["bytes"] = 3196;
    response["playing"] = true;
    _caller->routes["POST /api/v1/emulator/emu-1/control/audio/gs"] = {200, response};

    // No 'path' arg: the body must NOT carry a path field (server default applies)
    Json::Value args;
    args["action"] = "gs_dump_module";
    mcp::ToolResult result = RunTool(*_registry, "emulator_manage", args, *_caller);
    ASSERT_FALSE(result.isError);
    const auto* call1 = _caller->Last("POST", "/api/v1/emulator/emu-1/control/audio/gs");
    ASSERT_NE(call1, nullptr);
    EXPECT_EQ(call1->body["action"].asString(), "dump_module");
    EXPECT_FALSE(call1->body.isMember("path"));
    EXPECT_NE(result.text.find("3196"), std::string::npos);

    // Explicit path: forwarded verbatim
    args["path"] = "/tmp/mine.mod";
    RunTool(*_registry, "emulator_manage", args, *_caller);
    const auto* call2 = _caller->Last("POST", "/api/v1/emulator/emu-1/control/audio/gs");
    ASSERT_NE(call2, nullptr);
    EXPECT_EQ(call2->body["path"].asString(), "/tmp/mine.mod");
}

TEST_F(McpTools_Test, EmulatorManage_GsDumpModule_NoUploadSurfacesError)
{
    Json::Value error;
    error["error"] = "Not Found";
    error["message"] = "No completed module upload to dump (no COM30..D2 stream captured yet)";
    _caller->routes["POST /api/v1/emulator/emu-1/control/audio/gs"] = {404, error};

    Json::Value args;
    args["action"] = "gs_dump_module";
    mcp::ToolResult result = RunTool(*_registry, "emulator_manage", args, *_caller);

    EXPECT_TRUE(result.isError);
}

TEST_F(McpTools_Test, EmulatorManage_Create_PostsStartWithDefaultModel)
{
    Json::Value created;
    created["id"] = "emu-9";
    _caller->routes["POST /api/v1/emulator/start"] = {201, created};

    Json::Value args;
    args["action"] = "create";
    mcp::ToolResult result = RunTool(*_registry, "emulator_manage", args, *_caller);

    ASSERT_FALSE(result.isError);
    const FakeApiCaller::RecordedCall* call = _caller->Last("POST", "/api/v1/emulator/start");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["model"].asString(), mcp::TargetResolver::kDefaultAutoCreateModel);
}

// P0-2: a strict 400 from the WebAPI (non-creatable model) must surface as a
// tool error carrying the reason - the agent learns WHY the model is missing
// instead of silently ending up on a wrong machine.
TEST_F(McpTools_Test, EmulatorManage_Create_FailureSurfacesReason)
{
    Json::Value failure;
    failure["error"] = "Bad Request";
    failure["message"] = "model 'ATM710' is not supported by this build (PortDecoder::GetPortDecoderForModel - unknown model 6)";
    failure["requested_model"] = "ATM710";
    _caller->routes["POST /api/v1/emulator/start"] = {400, failure};

    Json::Value args;
    args["action"] = "create";
    args["model"] = "ATM710";
    mcp::ToolResult result = RunTool(*_registry, "emulator_manage", args, *_caller);

    EXPECT_TRUE(result.isError);
    EXPECT_NE(result.text.find("ATM710"), std::string::npos) << "text was: " << result.text;
    EXPECT_NE(result.text.find("not supported by this build"), std::string::npos) << "text was: " << result.text;
}

// P0-1: the machine identity fields the WebAPI now attaches to every
// lifecycle response must arrive intact in the tool's structured payload.
TEST_F(McpTools_Test, EmulatorManage_List_PassesThroughMachineIdentity)
{
    Json::Value emulators(Json::arrayValue);
    Json::Value instance;
    instance["id"] = "emu-1";
    instance["state"] = "running";
    instance["model"] = "PENTAGON";
    instance["model_full_name"] = "Pentagon";
    instance["ram_kb"] = 128;
    instance["video_mode"] = "Standard";
    instance["speed_multiplier"] = 1;
    instance["config_folder"] = "pentagon128k";
    emulators.append(instance);
    Json::Value body;
    body["emulators"] = emulators;
    _caller->routes["GET /api/v1/emulator"] = {200, body};

    Json::Value args;
    args["action"] = "list";
    mcp::ToolResult result = RunTool(*_registry, "emulator_manage", args, *_caller);

    ASSERT_FALSE(result.isError);
    ASSERT_TRUE(result.structured.isObject());
    ASSERT_TRUE(result.structured.isMember("emulators"));
    ASSERT_TRUE(result.structured["emulators"].isArray());
    ASSERT_EQ(result.structured["emulators"].size(), 1u);
    EXPECT_EQ(result.structured["emulators"][0]["model"].asString(), "PENTAGON");
    EXPECT_EQ(result.structured["emulators"][0]["ram_kb"].asInt(), 128);
    EXPECT_EQ(result.structured["emulators"][0]["config_folder"].asString(), "pentagon128k");
}

// Parity rule: 'server' exposes the same build fingerprint + models_creatable
// block that GET /api/v1/emulator/status serves and the CLI 'status' command
// prints - MCP is an equally important consumer, not a subordinate one.
TEST_F(McpTools_Test, EmulatorManage_Server_ForwardsStatusBlock)
{
    Json::Value status;
    status["server"]["version"] = "1.0.0";
    status["server"]["git_branch"] = "master";
    status["server"]["git_commit"] = "5719e27e";
    status["server"]["build_type"] = "Release";
    status["models_creatable"].append("48K");
    status["models_creatable"].append("PENTAGON");
    _caller->routes["GET /api/v1/emulator/status"] = {200, status};

    Json::Value args;
    args["action"] = "server";
    mcp::ToolResult result = RunTool(*_registry, "emulator_manage", args, *_caller);

    ASSERT_FALSE(result.isError);
    EXPECT_TRUE(_caller->Saw("GET", "/api/v1/emulator/status"));
    ASSERT_TRUE(result.structured.isObject());
    EXPECT_EQ(result.structured["server"]["git_branch"].asString(), "master");
    EXPECT_EQ(result.structured["server"]["git_commit"].asString(), "5719e27e");
    ASSERT_TRUE(result.structured["models_creatable"].isArray());
    ASSERT_EQ(result.structured["models_creatable"].size(), 2u);
    EXPECT_EQ(result.structured["models_creatable"][0].asString(), "48K");
}

// ===========================================================================
// load_software
// ===========================================================================

TEST_F(McpTools_Test, LoadSoftware_Snapshot_PostsSnapshotLoadWithPath)
{
    _caller->routes["POST /api/v1/emulator/emu-1/snapshot/load"] = {200, Json::Value(Json::objectValue)};

    Json::Value args;
    args["path"] = "/games/harrier.sna";
    mcp::ToolResult result = RunTool(*_registry, "load_software", args, *_caller);

    ASSERT_FALSE(result.isError);
    EXPECT_TRUE(_caller->Saw("POST", "/api/v1/emulator/emu-1/snapshot/load"));
    EXPECT_EQ(_caller->Last("POST", "/api/v1/emulator/emu-1/snapshot/load")->body["path"].asString(),
              "/games/harrier.sna");
}

TEST_F(McpTools_Test, LoadSoftware_Snapshot_CarriesTheCommitChoice)
{
    _caller->routes["POST /api/v1/emulator/emu-1/snapshot/load"] = {200, Json::Value(Json::objectValue)};

    Json::Value args;
    args["path"] = "/games/harrier.sna";
    args["commit"] = "legacy";
    mcp::ToolResult result = RunTool(*_registry, "load_software", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    const FakeApiCaller::RecordedCall* call = _caller->Last("POST", "/api/v1/emulator/emu-1/snapshot/load");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["commit"].asString(), "legacy");

    // No commit given: the body says nothing, the plan decides
    Json::Value plain;
    plain["path"] = "/games/other.sna";
    RunTool(*_registry, "load_software", plain, *_caller);
    EXPECT_FALSE(_caller->Last("POST", "/api/v1/emulator/emu-1/snapshot/load")->body.isMember("commit"));
}

TEST_F(McpTools_Test, LoadSoftware_Snapshot_CarriesTheSwitchModelChoice)
{
    _caller->routes["POST /api/v1/emulator/emu-1/snapshot/load"] = {200, Json::Value(Json::objectValue)};

    Json::Value args;
    args["path"] = "/games/exolon128.z80";
    args["switch_model"] = true;
    ASSERT_FALSE(RunTool(*_registry, "load_software", args, *_caller).isError);
    const FakeApiCaller::RecordedCall* call = _caller->Last("POST", "/api/v1/emulator/emu-1/snapshot/load");
    ASSERT_NE(call, nullptr);
    ASSERT_TRUE(call->body.isMember("switch_model"));
    EXPECT_TRUE(call->body["switch_model"].asBool());

    args["switch_model"] = false;
    RunTool(*_registry, "load_software", args, *_caller);
    EXPECT_FALSE(_caller->Last("POST", "/api/v1/emulator/emu-1/snapshot/load")->body["switch_model"].asBool());

    // Not given: the body says nothing, the launcher's rule decides
    Json::Value plain;
    plain["path"] = "/games/other.z80";
    RunTool(*_registry, "load_software", plain, *_caller);
    EXPECT_FALSE(_caller->Last("POST", "/api/v1/emulator/emu-1/snapshot/load")->body.isMember("switch_model"));
}

TEST_F(McpTools_Test, LoadSoftware_Rzx_CarriesTheSwitchModelChoice)
{
    Json::Value args;
    args["path"] = "/nonexistent/game.rzx";
    args["switch_model"] = false;
    ASSERT_FALSE(RunTool(*_registry, "load_software", args, *_caller).isError);
    const FakeApiCaller::RecordedCall* call = _caller->Last("POST", "/api/v1/emulator/emu-1/rzx/play");
    ASSERT_NE(call, nullptr);
    ASSERT_TRUE(call->body.isMember("switch_model"));
    EXPECT_FALSE(call->body["switch_model"].asBool());
}

TEST_F(McpTools_Test, LoadSoftware_Inspect_AsksWhatALoadWouldDoAndLoadsNothing)
{
    _caller->routes["POST /api/v1/emulator/emu-1/snapshot/inspect"] = {200, Json::Value(Json::objectValue)};

    Json::Value args;
    args["path"] = "/games/harrier.sna";
    args["inspect"] = true;
    args["commit"] = "sprinter-zx";
    mcp::ToolResult result = RunTool(*_registry, "load_software", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    const FakeApiCaller::RecordedCall* call = _caller->Last("POST", "/api/v1/emulator/emu-1/snapshot/inspect");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["path"].asString(), "/games/harrier.sna");
    EXPECT_EQ(call->body["commit"].asString(), "sprinter-zx");
    EXPECT_FALSE(_caller->Saw("POST", "/api/v1/emulator/emu-1/snapshot/load")) << "inspect writes nothing";
}

TEST_F(McpTools_Test, LoadSoftware_CommitIsAName)
{
    Json::Value args;
    args["path"] = "/games/harrier.sna";
    args["commit"] = "x&y=1";
    mcp::ToolResult result = RunTool(*_registry, "load_software", args, *_caller);
    EXPECT_TRUE(result.isError);
    EXPECT_NE(result.text.find("name"), std::string::npos);
    EXPECT_TRUE(_caller->calls.empty());
}

TEST_F(McpTools_Test, LoadSoftware_Rzx_PostsRzxPlay)
{
    Json::Value args;
    args["path"] = "/nonexistent/game.rzx";
    mcp::ToolResult result = RunTool(*_registry, "load_software", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    const FakeApiCaller::RecordedCall* call = _caller->Last("POST", "/api/v1/emulator/emu-1/rzx/play");
    ASSERT_NE(call, nullptr) << "an .rzx plays through rzx/play, which switches the model when needed";
    EXPECT_EQ(call->body["path"].asString(), "/nonexistent/game.rzx");
    EXPECT_FALSE(_caller->Saw("POST", "/api/v1/emulator/emu-1/snapshot/load"));
}

TEST_F(McpTools_Test, LoadSoftware_TapeWithPlay_LoadsThenPlays)
{
    _caller->routes["POST /api/v1/emulator/emu-1/tape/load"] = {200, Json::Value(Json::objectValue)};
    _caller->routes["POST /api/v1/emulator/emu-1/tape/play"] = {200, Json::Value(Json::objectValue)};

    Json::Value args;
    args["path"] = "game.tzx";
    args["play"] = true;
    mcp::ToolResult result = RunTool(*_registry, "load_software", args, *_caller);

    ASSERT_FALSE(result.isError);
    EXPECT_TRUE(_caller->Saw("POST", "/api/v1/emulator/emu-1/tape/load"));
    EXPECT_TRUE(_caller->Saw("POST", "/api/v1/emulator/emu-1/tape/play"));
}

// F5: an agent may see only the text: the play answer (the deck after the call) goes into it
TEST_F(McpTools_Test, LoadSoftware_TapeWithPlay_TextCarriesThePlayAnswer)
{
    _caller->routes["POST /api/v1/emulator/emu-1/tape/load"] = {200, Json::Value(Json::objectValue)};
    Json::Value played(Json::objectValue);
    played["status"] = "success";
    played["result"] = "end_of_tape";
    played["playing"] = false;
    played["message"] = "Tape not started: no block with a signal from the cursor to the end of the tape. Tape: ended "
                        "(end of tape: rewind or seek to play again), past the last of 2 block(s)";
    _caller->routes["POST /api/v1/emulator/emu-1/tape/play"] = {200, played};

    Json::Value args;
    args["path"] = "game.tzx";
    args["play"] = true;
    mcp::ToolResult result = RunTool(*_registry, "load_software", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("Loaded tape game.tzx into emu-1. Tape not started"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("Tape: ended"), std::string::npos) << result.text;
    EXPECT_EQ(result.text.find("started playback"), std::string::npos) << "the text must not claim what did not happen";
    EXPECT_FALSE(result.structured["playing"].asBool());

    // An answer without a message (an older build): the old wording
    _caller->routes["POST /api/v1/emulator/emu-1/tape/play"] = {200, Json::Value(Json::objectValue)};
    result = RunTool(*_registry, "load_software", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("Tape playback started"), std::string::npos) << result.text;
}

TEST_F(McpTools_Test, LoadSoftware_TapeAutostart_PlaysTypesLoadAndKeepsAPausedMachinePaused)
{
    Json::Value state(Json::objectValue);
    state["is_running"] = true;
    state["is_paused"] = true;
    _caller->routes["GET /api/v1/emulator/emu-1"] = {200, state};
    Json::Value typed(Json::objectValue);
    typed["success"] = true;
    typed["editor"] = "48 BASIC";
    _caller->routes["POST /api/v1/emulator/emu-1/basic/run"] = {200, typed};

    Json::Value args;
    args["path"] = "game.tap";
    args["autostart"] = true;
    mcp::ToolResult result = RunTool(*_registry, "load_software", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("LOAD \"\" typed (48 BASIC)"), std::string::npos) << result.text;
    // The order: load, play, wake the paused machine, type, pause it again
    std::vector<std::string> sequence;
    for (const auto& call : _caller->calls)
        if (call.method == "POST")
            sequence.push_back(call.path.substr(std::string("/api/v1/emulator/emu-1").size()));
    const std::vector<std::string> expected = {"/tape/load", "/tape/play", "/resume", "/basic/run", "/pause"};
    EXPECT_EQ(sequence, expected);
    EXPECT_EQ(_caller->Last("POST", "/api/v1/emulator/emu-1/basic/run")->body["command"].asString(), "LOAD \"\"");
}

TEST_F(McpTools_Test, LoadSoftware_TapeAutostart_StartsAMachineNotYetStartedAndPausesIt)
{
    // A slot change restarts a paused machine without starting it; run_frames on it leave a pause behind
    Json::Value state(Json::objectValue);
    state["is_running"] = false;
    state["is_paused"] = false;
    _caller->routes["GET /api/v1/emulator/emu-1"] = {200, state};

    Json::Value args;
    args["path"] = "game.tap";
    args["autostart"] = true;
    mcp::ToolResult result = RunTool(*_registry, "load_software", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    std::vector<std::string> sequence;
    for (const auto& call : _caller->calls)
        if (call.method == "POST")
            sequence.push_back(call.path.substr(std::string("/api/v1/emulator/emu-1").size()));
    const std::vector<std::string> expected = {"/tape/load", "/tape/play", "/start", "/resume", "/basic/run", "/pause"};
    EXPECT_EQ(sequence, expected);
}

TEST_F(McpTools_Test, LoadSoftware_TapeAutostart_ANotTypedLoadIsAnError)
{
    Json::Value state(Json::objectValue);
    state["is_running"] = true;
    state["is_paused"] = false;
    _caller->routes["GET /api/v1/emulator/emu-1"] = {200, state};
    Json::Value busy(Json::objectValue);
    busy["message"] = "a program is running";
    _caller->routes["POST /api/v1/emulator/emu-1/basic/run"] = {409, busy};

    Json::Value args;
    args["path"] = "game.tap";
    args["autostart"] = true;
    mcp::ToolResult result = RunTool(*_registry, "load_software", args, *_caller);

    EXPECT_TRUE(result.isError);
    EXPECT_NE(result.text.find("a program is running"), std::string::npos) << result.text;
    EXPECT_FALSE(_caller->Saw("POST", "/api/v1/emulator/emu-1/pause")) << "a running machine is left running";
}

TEST_F(McpTools_Test, LoadSoftware_Disk_UsesDriveParameter)
{
    _caller->routes["POST /api/v1/emulator/emu-1/disk/B/insert"] = {200, Json::Value(Json::objectValue)};

    Json::Value args;
    args["path"] = "disk.trd";
    args["drive"] = "B";
    RunTool(*_registry, "load_software", args, *_caller);

    EXPECT_TRUE(_caller->Saw("POST", "/api/v1/emulator/emu-1/disk/B/insert"));
}

TEST_F(McpTools_Test, LoadSoftware_MgtAutostart_ForwardsTheBasicAndSaysThePlan)
{
    Json::Value answer(Json::objectValue);
    answer["status"] = "success";
    answer["autostarted"] = true;
    answer["autostart_message"] = "Autostart: RUN (G+DOS from the disk)";
    answer["plan"] = "run";
    answer["basic"] = "48";
    _caller->routes["POST /api/v1/emulator/emu-1/disk/A/insert"] = {200, answer};

    Json::Value args;
    args["path"] = "no-such-dir/work.mgt";  // not a local file: the path goes in the JSON body
    args["autostart"] = true;
    args["basic"] = "48";
    mcp::ToolResult result = RunTool(*_registry, "load_software", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    const auto* call = _caller->Last("POST", "/api/v1/emulator/emu-1/disk/A/insert");
    ASSERT_NE(call, nullptr);
    EXPECT_TRUE(call->body["autostart"].asBool());
    EXPECT_EQ(call->body["basic"].asString(), "48");
    // An agent may see only the text: the plan, its BASIC and where the progress is
    EXPECT_NE(result.text.find("plan run, 48 BASIC"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("inspect_state fdc"), std::string::npos) << result.text;
}

TEST_F(McpTools_Test, LoadSoftware_UnknownExtension_IsError)
{
    Json::Value args;
    args["path"] = "movie.mp4";
    mcp::ToolResult result = RunTool(*_registry, "load_software", args, *_caller);

    EXPECT_TRUE(result.isError);
    EXPECT_NE(result.text.find("Unsupported file type"), std::string::npos);
    EXPECT_TRUE(_caller->calls.empty()); // rejected before any HTTP traffic
}

TEST_F(McpTools_Test, LoadSoftware_MissingPath_IsError)
{
    Json::Value args;
    mcp::ToolResult result = RunTool(*_registry, "load_software", args, *_caller);
    EXPECT_TRUE(result.isError);
    EXPECT_NE(result.text.find("Missing 'path'"), std::string::npos);
}

// ===========================================================================
// control_execution
// ===========================================================================

TEST_F(McpTools_Test, ControlExecution_Step_PostsStepEndpoint)
{
    _caller->routes["POST /api/v1/emulator/emu-1/step"] = {200, Json::Value(Json::objectValue)};

    Json::Value args;
    args["action"] = "step";
    RunTool(*_registry, "control_execution", args, *_caller);
    EXPECT_TRUE(_caller->Saw("POST", "/api/v1/emulator/emu-1/step"));
}

TEST_F(McpTools_Test, ControlExecution_RunFrames_SendsFrameCount)
{
    _caller->routes["POST /api/v1/emulator/emu-1/run_frames"] = {200, Json::Value(Json::objectValue)};

    Json::Value args;
    args["action"] = "run_frames";
    args["frames"] = 5;
    RunTool(*_registry, "control_execution", args, *_caller);

    const FakeApiCaller::RecordedCall* call = _caller->Last("POST", "/api/v1/emulator/emu-1/run_frames");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["frames"].asUInt(), 5u);
}

TEST_F(McpTools_Test, ControlExecution_BreakpointAdd_PostsBreakpointsWithAddress)
{
    _caller->routes["POST /api/v1/emulator/emu-1/breakpoints"] = {200, Json::Value(Json::objectValue)};

    Json::Value args;
    args["action"] = "bp_add";
    args["address"] = "0x8000";
    RunTool(*_registry, "control_execution", args, *_caller);

    EXPECT_TRUE(_caller->Saw("POST", "/api/v1/emulator/emu-1/breakpoints"));
}

TEST_F(McpTools_Test, ControlExecution_PortOut_PostsPortAndValue)
{
    Json::Value reply;
    reply["port"] = "0x13AF";
    reply["value"] = "0x20";
    reply["moment"] = "paused";
    _caller->routes["POST /api/v1/emulator/emu-1/ports/out"] = {200, reply};

    Json::Value args;
    args["action"] = "port_out";
    args["port"] = "#13AF";
    args["value"] = "0x20";
    mcp::ToolResult result = RunTool(*_registry, "control_execution", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    ASSERT_TRUE(_caller->Saw("POST", "/api/v1/emulator/emu-1/ports/out"));
    EXPECT_EQ(_caller->calls.back().body["port"].asString(), "#13AF") << "the text goes to the server as given";
    EXPECT_EQ(_caller->calls.back().body["value"].asString(), "0x20");
    EXPECT_EQ(result.text, "Port 0x13AF <- 0x20 (paused)");

    Json::Value missing;
    missing["action"] = "port_out";
    missing["port"] = "0x7FFD";
    EXPECT_TRUE(RunTool(*_registry, "control_execution", missing, *_caller).isError);
}

TEST_F(McpTools_Test, ControlExecution_Wait_LongPolls)
{
    Json::Value reply;
    reply["seq"] = 43;
    reply["changed"] = true;
    reply["state"] = "paused";
    reply["pause"]["reason"] = "breakpoint";
    reply["pause"]["breakpoint_id"] = 3;
    reply["pause"]["address"] = 0x8000;
    _caller->routes["GET /api/v1/emulator/emu-1/debug/wait?timeout_ms=5000&since=42"] = {200, reply};

    Json::Value args;
    args["action"] = "wait";
    args["since"] = 42;
    args["timeout_ms"] = 5000;
    mcp::ToolResult result = RunTool(*_registry, "control_execution", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_EQ(result.text, "Changed: seq 43, paused at breakpoint #3 (8000)");
}

/// Frame watches (docs/inprogress/2026-11-03-run-until-watches): run_until posts the rules (condition as `if`) and
/// answers the server's text; watch_add / watch_list / watch_remove; wait names the watch that paused
TEST_F(McpTools_Test, ControlExecution_RunUntil_PostsTheRulesAndAnswersTheText)
{
    Json::Value reply;
    reply["met"] = true;
    reply["outcome"] = "met";
    reply["frames"] = 84;
    reply["text"] = "met at frame 170 after 84 frames (text, row \"(c) 1982 Sinclair Research Ltd\"), PC #12A9, 31 ms; paused";
    _caller->routes["POST /api/v1/emulator/emu-1/run_until"] = {200, reply};

    Json::Value args;
    args["action"] = "run_until";
    args["text"] = "1982";
    args["condition"] = "M(#5C3A) == 255";
    args["match"] = "any";
    args["max_frames"] = 500;
    args["label"] = "ignored";  // a watch option: not sent to run_until
    mcp::ToolResult result = RunTool(*_registry, "control_execution", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    ASSERT_TRUE(_caller->Saw("POST", "/api/v1/emulator/emu-1/run_until"));
    const Json::Value& body = _caller->calls.back().body;
    EXPECT_EQ(body["text"].asString(), "1982");
    EXPECT_EQ(body["if"].asString(), "M(#5C3A) == 255");
    EXPECT_EQ(body["max_frames"].asUInt(), 500u);
    EXPECT_FALSE(body.isMember("label"));
    EXPECT_EQ(result.text, reply["text"].asString());

    Json::Value refused;
    refused["error"] = "Bad Request";
    refused["message"] = "nothing to wait for: give if, text, screen or event";
    _caller->routes["POST /api/v1/emulator/emu-1/run_until"] = {400, refused};
    Json::Value empty;
    empty["action"] = "run_until";
    result = RunTool(*_registry, "control_execution", empty, *_caller);
    EXPECT_TRUE(result.isError);
    EXPECT_NE(result.text.find("nothing to wait for"), std::string::npos) << result.text;
}

TEST_F(McpTools_Test, ControlExecution_Watches_AddListRemoveAndWaitNamesTheWatch)
{
    Json::Value added;
    added["id"] = 1;
    added["text"] = "watch 1 armed: text \"GAME OVER\" -> pause, once";
    _caller->routes["POST /api/v1/emulator/emu-1/watches"] = {201, added};
    Json::Value args;
    args["action"] = "watch_add";
    args["text"] = "GAME OVER";
    args["label"] = "over";
    args["then"] = "pause";
    args["max_frames"] = 9;  // a run_until option: not sent to a watch
    mcp::ToolResult result = RunTool(*_registry, "control_execution", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_EQ(_caller->calls.back().body["label"].asString(), "over");
    EXPECT_FALSE(_caller->calls.back().body.isMember("max_frames"));
    EXPECT_EQ(result.text, added["text"].asString());

    Json::Value listed;
    listed["text"] = "1 watch(es)\n  1 over: text \"GAME OVER\" -> pause, once; armed at frame 10, 0 hit(s)";
    _caller->routes["GET /api/v1/emulator/emu-1/watches"] = {200, listed};
    Json::Value list;
    list["action"] = "watch_list";
    result = RunTool(*_registry, "control_execution", list, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_EQ(result.text, listed["text"].asString());

    Json::Value removed;
    removed["text"] = "1 watch(es) removed";
    _caller->routes["DELETE /api/v1/emulator/emu-1/watches/all"] = {200, removed};
    Json::Value remove;
    remove["action"] = "watch_remove";
    remove["watch_id"] = "all";
    result = RunTool(*_registry, "control_execution", remove, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    Json::Value noId;
    noId["action"] = "watch_remove";
    EXPECT_TRUE(RunTool(*_registry, "control_execution", noId, *_caller).isError);

    Json::Value reply;
    reply["seq"] = 8;
    reply["changed"] = true;
    reply["state"] = "paused";
    reply["pause"]["reason"] = "watch";
    reply["pause"]["watch_id"] = 1;
    reply["pause"]["watch_label"] = "over";
    reply["pause"]["frame"] = 4521;
    reply["pause"]["reasons"].append("text");
    reply["pause"]["text_line"] = "GAME OVER";
    _caller->routes["GET /api/v1/emulator/emu-1/debug/wait?timeout_ms=10000&since=7"] = {200, reply};
    Json::Value wait;
    wait["action"] = "wait";
    wait["since"] = 7;
    result = RunTool(*_registry, "control_execution", wait, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_EQ(result.text, "Changed: seq 8, paused at watch 1 over, frame 4521 (text, row \"GAME OVER\")");
}

// ===========================================================================
// emulator_manage: ZX-bus slots (SlotControl through the WebAPI /slots routes)
// ===========================================================================

TEST_F(McpTools_Test, EmulatorManage_SlotsPlug_PostsTheChangeBody)
{
    Json::Value response;
    response["ok"] = true;
    response["status"] = "applied";
    response["plan"]["lines"].append("plug multisound -> zxbus.2: allowed, fit real");
    response["plan"]["lines"].append("removes zxbus.1 = gs [ram=512k rom=1.05]: shares `gs`");
    response["restart"]["restarted"] = true;
    response["restart"]["previousEmulatorId"] = "emu-1";
    response["restart"]["emulatorId"] = "emu-2";
    response["restart"]["started"] = true;
    response["media"]["lines"].append("sd.ngs closed");
    _caller->routes["POST /api/v1/emulator/emu-1/slots/zxbus.next/plug"] = {200, response};

    Json::Value args;
    args["action"] = "slots_plug";
    args["slot"] = "zxbus.next";
    args["card"] = "multisound";
    args["options"] = "dip=ym,saa gsRam=2m";
    args["replace_if_incompatible"] = true;
    args["media_disposition"] = "discard";
    mcp::ToolResult result = RunTool(*_registry, "emulator_manage", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    const auto* call = _caller->Last("POST", "/api/v1/emulator/emu-1/slots/zxbus.next/plug");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["card"].asString(), "multisound");
    EXPECT_EQ(call->body["options"].asString(), "dip=ym,saa gsRam=2m");
    EXPECT_TRUE(call->body["replaceIfIncompatible"].asBool());
    EXPECT_EQ(call->body["mediaDisposition"].asString(), "discard");
    EXPECT_NE(result.text.find("removes zxbus.1 = gs"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("restarted: emulator emu-1 -> emu-2 (running)"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("media: sd.ngs closed"), std::string::npos) << result.text;
}

// A refusal (409) is an error that carries the whole plan: every card the flag would remove
TEST_F(McpTools_Test, EmulatorManage_SlotsPlug_RefusalCarriesThePlan)
{
    Json::Value response;
    response["ok"] = false;
    response["status"] = "refused";
    response["message"] = "needs replaceIfIncompatible: shares `gs`";
    response["plan"]["lines"].append("removes zxbus.1 = gs [ram=512k rom=1.05]: shares `gs`");
    _caller->routes["POST /api/v1/emulator/emu-1/slots/auto/plug"] = {409, response};

    Json::Value args;
    args["action"] = "slots_plug";
    args["card"] = "neogs";
    mcp::ToolResult result = RunTool(*_registry, "emulator_manage", args, *_caller);

    EXPECT_TRUE(result.isError);
    EXPECT_TRUE(_caller->Saw("POST", "/api/v1/emulator/emu-1/slots/auto/plug")) << "no slot: the planner's choice";
    EXPECT_NE(result.text.find("slots: refused: needs replaceIfIncompatible"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("removes zxbus.1 = gs"), std::string::npos) << result.text;
}

// network_configure (owner decision Q11): the settings and the slot flags go to POST /network/config; a card change
// replies as a slot change (plan, restart), the other settings as accepted
TEST_F(McpTools_Test, EmulatorManage_NetworkConfigure_PostsTheSettings)
{
    Json::Value response;
    response["ok"] = true;
    response["status"] = "applied";
    response["op"] = "network";
    response["plan"]["lines"].append("plug zxnetusb -> zxbus.1: allowed, fit real");
    response["restart"]["restarted"] = true;
    response["restart"]["previousEmulatorId"] = "emu-1";
    response["restart"]["emulatorId"] = "emu-2";
    response["restart"]["started"] = true;
    response["network"]["note"] = "the other settings were applied to the restarted machine";
    _caller->routes["POST /api/v1/emulator/emu-1/network/config"] = {200, response};

    Json::Value args;
    args["action"] = "network_configure";
    EXPECT_TRUE(RunTool(*_registry, "emulator_manage", args, *_caller).isError) << "needs settings";

    args["settings"]["card"] = "zxnetusb";
    args["settings"]["host_access"] = false;
    args["replace_if_incompatible"] = true;
    args["dry_run"] = false;
    mcp::ToolResult result = RunTool(*_registry, "emulator_manage", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    const auto* call = _caller->Last("POST", "/api/v1/emulator/emu-1/network/config");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["card"].asString(), "zxnetusb");
    EXPECT_FALSE(call->body["host_access"].asBool());
    EXPECT_TRUE(call->body["replaceIfIncompatible"].asBool());
    EXPECT_FALSE(call->body["dryRun"].asBool());
    EXPECT_EQ(result.text.rfind("network: applied", 0), 0u) << result.text;
    EXPECT_NE(result.text.find("restarted: emulator emu-1 -> emu-2 (running)"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("network: the other settings were applied"), std::string::npos) << result.text;

    Json::Value refused;
    refused["ok"] = false;
    refused["status"] = "refused";
    refused["message"] = "needs replaceIfIncompatible: `zx-wifi` is a `zxbus` card";
    _caller->routes["POST /api/v1/emulator/emu-1/network/config"] = {409, refused};
    args["replace_if_incompatible"] = false;
    result = RunTool(*_registry, "emulator_manage", args, *_caller);
    EXPECT_TRUE(result.isError);
    EXPECT_NE(result.text.find("network: refused: needs replaceIfIncompatible"), std::string::npos) << result.text;
}

TEST_F(McpTools_Test, EmulatorManage_SlotsRemoveSetCatalogMatrix_Routes)
{
    Json::Value args;
    args["action"] = "slots_remove";
    EXPECT_TRUE(RunTool(*_registry, "emulator_manage", args, *_caller).isError) << "remove needs a slot";

    args["slot"] = "zxbus.1";
    args["dry_run"] = true;
    RunTool(*_registry, "emulator_manage", args, *_caller);
    const auto* remove = _caller->Last("POST", "/api/v1/emulator/emu-1/slots/zxbus.1/remove");
    ASSERT_NE(remove, nullptr);
    EXPECT_TRUE(remove->body["dryRun"].asBool());

    Json::Value set;
    set["action"] = "slots_set";
    set["slot"] = "zxbus.1";
    set["options"]["ctrlMask"] = "classic";
    RunTool(*_registry, "emulator_manage", set, *_caller);
    const auto* options = _caller->Last("POST", "/api/v1/emulator/emu-1/slots/zxbus.1/options");
    ASSERT_NE(options, nullptr);
    EXPECT_EQ(options->body["options"]["ctrlMask"].asString(), "classic");

    Json::Value catalog;
    catalog["model"] = "PENTAGON";
    Json::Value card;
    card["id"] = "multisound";
    card["name"] = "ZX-MultiSound rev.A2";
    card["thisMachine"]["outcome"] = "fits";
    card["thisMachine"]["slot"] = "zxbus.next";
    card["thisMachine"]["fit"] = "real";
    catalog["cards"].append(card);
    _caller->routes["GET /api/v1/emulator/emu-1/slots/catalog"] = {200, catalog};
    Json::Value list;
    list["action"] = "slots_catalog";
    mcp::ToolResult listed = RunTool(*_registry, "emulator_manage", list, *_caller);
    ASSERT_FALSE(listed.isError) << listed.text;
    EXPECT_NE(listed.text.find("- multisound (ZX-MultiSound rev.A2): fits in zxbus.next, fit real"), std::string::npos)
        << listed.text;

    Json::Value matrix;
    matrix["action"] = "slots_matrix";
    matrix["table"] = "cards";
    RunTool(*_registry, "emulator_manage", matrix, *_caller);
    EXPECT_TRUE(_caller->Saw("GET", "/api/v1/emulator/emu-1/slots/matrix?table=cards"));
}

// A model switch reports the cards it carried and dropped (R-OP-9) from the reply's report lines
TEST_F(McpTools_Test, EmulatorManage_SwitchModel_ReportsTheSlotCarry)
{
    Json::Value response;
    response["new_emulator_id"] = "emu-2";
    response["report"].append("zxbus.2 = multisound not carried to ZX-Spectrum 128k: the bus has no IORQGE");
    _caller->routes["POST /api/v1/emulator/emu-1/model"] = {200, response};

    Json::Value args;
    args["action"] = "switch_model";
    args["model"] = "128K";
    mcp::ToolResult result = RunTool(*_registry, "emulator_manage", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("new emulator emu-2"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("multisound not carried"), std::string::npos) << result.text;
}

// The create body carries the slot set in the [SLOTS] key form
TEST_F(McpTools_Test, EmulatorManage_CreateWithSlots_PassesTheSet)
{
    Json::Value args;
    args["action"] = "create";
    args["model"] = "PENTAGON";
    args["slots"]["zxbus.1"] = "multisound";
    args["slots"]["ay-socket"] = "none";
    RunTool(*_registry, "emulator_manage", args, *_caller);
    const auto* call = _caller->Last("POST", "/api/v1/emulator/start");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["slots"]["zxbus.1"].asString(), "multisound");
    EXPECT_EQ(call->body["slots"]["ay-socket"].asString(), "none");
}

// The lightweight player's inspector (gs-debugger A10) reaches the text: the interpreter's state and the player
TEST_F(McpTools_Test, InspectState_GsLightweightInterpreterAndPlayer)
{
    Json::Value gs;
    gs["available"] = true;
    gs["device"] = "General Sound (lightweight mod player, 4 x 8-bit DAC)";
    gs["page"] = 0;
    gs["ram_kb"] = 512;
    gs["rom_loaded"] = false;
    gs["interpreter"]["text"] = "Upload, 2,000 of 3,196 bytes";
    gs["interpreter"]["state"] = "upload";
    gs["interpreter"]["command"] = 0x30;
    gs["interpreter"]["command_name"] = "Load module";
    gs["interpreter"]["params_queued"] = 0;
    gs["interpreter"]["replies_queued"] = 0;
    gs["player"]["state"] = "playing";
    gs["player"]["loaded"] = true;
    gs["player"]["modules"][0]["name"] = "demo";
    gs["player"]["position"] = 1;
    gs["player"]["song_length"] = 2;
    gs["player"]["pattern"] = 1;
    gs["player"]["row"] = 12;
    gs["player"]["tick"] = 3;
    gs["player"]["speed"] = 6;
    gs["player"]["bpm"] = 125;
    gs["player"]["samples"] = Json::Value(Json::arrayValue);
    Json::Value voice;
    voice["channel"] = 0;
    voice["sample"] = 1;
    voice["volume"] = 63;
    voice["period"] = 428;
    voice["note"] = "C-2";
    gs["player"]["channels"].append(voice);
    gs["player"]["fx"]["count"] = 0;
    _caller->routes["GET /api/v1/emulator/emu-1/state/audio/gs"] = {200, gs};

    Json::Value args;
    args["aspects"].append("audio_gs");
    mcp::ToolResult result = RunTool(*_registry, "inspect_state", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("interpreter: Upload, 2,000 of 3,196 bytes (state upload, last command #30 Load module"),
              std::string::npos)
        << result.text;
    EXPECT_NE(result.text.find("player: playing 'demo', pos 1/2 pattern 1 row 12 tick 3, speed 6, 125 BPM"),
              std::string::npos)
        << result.text;
    EXPECT_NE(result.text.find("voice0: sample 1 vol 63 period 428 C-2"), std::string::npos) << result.text;
}

// The ZX-MultiSound aspects read their WebAPI reports and summarize them; a card that is not fitted is a line, not an
// error
TEST_F(McpTools_Test, InspectState_MultiSoundAndMidiAspects)
{
    Json::Value card;
    card["available"] = true;
    card["card"] = "ZX-MultiSound (UzixLS)";
    card["slot"] = "zxbus.1";
    card["options"]["text"] = "dip=ym,saa,gs,sd gsRam=1m ctrlMask=pro";
    card["logic"]["fm_muted"] = false;
    card["saa"]["sound_enabled"] = true;
    card["gs"]["firmware_ready"] = true;
    card["gs"]["device"] = "General Sound (ZX-MultiSound)";
    card["gs"]["strip"] = "GS Z80 16 MHz · PC #0C32";
    card["gs"]["ram_kb"] = 1024;
    card["midi"]["bytes_received"] = 3;
    card["midi"]["active_voices"] = 1;
    _caller->routes["GET /api/v1/emulator/emu-1/state/audio/multisound"] = {200, card};
    Json::Value midi;
    midi["available"] = true;
    midi["bank"]["status"] = "loaded";
    midi["active_voices"] = 1;
    midi["polyphony_limit"] = 38;
    midi["counters"]["bytes_received"] = 3;
    midi["counters"]["framing_errors"] = 0;
    Json::Value part;
    part["channel"] = 1;
    part["program"] = 1;
    part["preset"] = "Grand Piano";
    part["active_voices"] = 1;
    part["notes"].append("C4");
    midi["parts"].append(part);
    _caller->routes["GET /api/v1/emulator/emu-1/state/audio/midi"] = {200, midi};

    Json::Value args;
    args["aspects"].append("audio_multisound");
    args["aspects"].append("audio_midi");
    mcp::ToolResult result = RunTool(*_registry, "inspect_state", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("[audio_multisound] ZX-MultiSound (UzixLS) in zxbus.1, dip=ym,saa,gs,sd gsRam=1m ctrlMask=pro; "
                               "FM on, SAA on, GS ready, MIDI 3 byte(s), 1 voice(s)"),
              std::string::npos)
        << result.text;
    // Its General Sound (the debugger's `ms` CPU): the strip and where its card panes are read
    EXPECT_NE(result.text.find("gs (cpu ms): GS Z80 16 MHz · PC #0C32; General Sound (ZX-MultiSound), ram 1024 KB"),
              std::string::npos)
        << result.text;
    EXPECT_NE(result.text.find("device_history zxbus.1.gs.commands"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("[audio_midi] bank loaded, voices 1/38"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("ch1 prog 1 Grand Piano: C4"), std::string::npos) << result.text;

    Json::Value missing;
    missing["message"] = "no ZX-MultiSound card fitted";
    _caller->routes["GET /api/v1/emulator/emu-1/state/audio/multisound"] = {404, missing};
    Json::Value one;
    one["aspects"].append("audio_multisound");
    result = RunTool(*_registry, "inspect_state", one, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("[audio_multisound] no ZX-MultiSound card fitted"), std::string::npos) << result.text;
}

TEST_F(McpTools_Test, InspectState_SlotsAspect_SummarizesTheReport)
{
    Json::Value report;
    report["ok"] = true;
    report["available"] = true;
    report["model"] = "PENTAGON";
    report["board"] = "Pentagon-1024SL v2.2 class";
    report["source"] = "[SLOTS]";
    Json::Value slot;
    slot["slot"] = "zxbus.1";
    slot["card"] = "multisound";
    slot["options"] = "dip=ym,saa,gs,sd gsRam=1m ctrlMask=pro";
    slot["fit"] = "real";
    slot["state"] = "active";
    report["slots"].append(slot);
    Json::Value ay;
    ay["id"] = "ay";
    ay["state"] = "shadowed by zxbus.1";
    Json::Value port;
    port["range"] = "#E002/#E000";
    ay["ports"].append(port);
    report["builtIns"].append(ay);
    _caller->routes["GET /api/v1/emulator/emu-1/slots"] = {200, report};

    Json::Value args;
    args["aspects"].append("slots");
    mcp::ToolResult result = RunTool(*_registry, "inspect_state", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("zxbus.1 = multisound [dip=ym,saa,gs,sd gsRam=1m ctrlMask=pro] fit real, active"),
              std::string::npos)
        << result.text;
    EXPECT_NE(result.text.find("built-in ay: shadowed by zxbus.1, ports #E002/#E000"), std::string::npos) << result.text;
}

// The ZX Next report aspects (design-automation-coverage.md): each reads its WebAPI route with the nr_ parameters as the query, and a
// machine that is not a Next is a line, not an error
TEST_F(McpTools_Test, InspectState_NextReportAspects_UseTheirRoutesAndQueries)
{
    struct Case
    {
        const char* aspect;
        const char* path;
    };
    for (const Case& c : {Case{"next_dma", "/api/v1/emulator/emu-1/state/next/dma"}, Case{"next_video", "/api/v1/emulator/emu-1/state/next/video"},
                          Case{"next_palette", "/api/v1/emulator/emu-1/state/next/palette?palette=sprites_1&range=0-15"},
                          Case{"next_ports", "/api/v1/emulator/emu-1/state/next/ports?port=6B&access=w"},
                          Case{"next_nextreg", "/api/v1/emulator/emu-1/state/next/nextreg?reg=07&changed=true"},
                          Case{"next_copper", "/api/v1/emulator/emu-1/state/next/copper?from=16&count=8&raw=true"},
                          Case{"next_sprites", "/api/v1/emulator/emu-1/state/next/sprites?from=16&count=8&all=true"},
                          Case{"next_pixel", "/api/v1/emulator/emu-1/state/next/pixel?x=105&y=87&sx=1"}})
    {
        _caller->calls.clear();
        Json::Value report;
        report["available"] = true;
        _caller->routes[std::string("GET ") + c.path] = {200, report};
        Json::Value args;
        args["aspects"].append(c.aspect);
        args["nr_palette"] = "sprites_1";
        args["nr_range"] = "0-15";
        args["nr_port"] = "6B";
        args["nr_access"] = "w";
        args["nr_reg"] = "07";
        args["nr_changed"] = true;
        args["nr_from"] = "16";
        args["nr_count"] = "8";
        args["nr_raw"] = true;
        args["nr_all"] = true;
        args["nr_x"] = "105";
        args["nr_y"] = "87";
        args["nr_sx"] = "1";
        mcp::ToolResult result = RunTool(*_registry, "inspect_state", args, *_caller);
        ASSERT_FALSE(result.isError) << c.aspect << ": " << result.text;
        EXPECT_TRUE(_caller->Saw("GET", c.path)) << c.aspect;
        EXPECT_NE(result.text.find(std::string("[") + c.aspect + "]"), std::string::npos) << result.text;
    }
}

TEST_F(McpTools_Test, InspectState_NextReportAspects_WithoutParametersAskForNoQuery)
{
    Json::Value report;
    report["available"] = true;
    _caller->routes["GET /api/v1/emulator/emu-1/state/next/palette"] = {200, report};
    _caller->routes["GET /api/v1/emulator/emu-1/state/next/ports"] = {200, report};
    _caller->routes["GET /api/v1/emulator/emu-1/state/next/nextreg"] = {200, report};
    Json::Value args;
    args["aspects"].append("next_palette");
    args["aspects"].append("next_ports");
    args["aspects"].append("next_nextreg");
    mcp::ToolResult result = RunTool(*_registry, "inspect_state", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_TRUE(_caller->Saw("GET", "/api/v1/emulator/emu-1/state/next/palette"));
    EXPECT_TRUE(_caller->Saw("GET", "/api/v1/emulator/emu-1/state/next/ports"));
    EXPECT_TRUE(_caller->Saw("GET", "/api/v1/emulator/emu-1/state/next/nextreg"));
}

TEST_F(McpTools_Test, InspectState_NextReportAspects_SummarizeTheReports)
{
    Json::Value dma;
    dma["available"] = true;
    dma["mode"] = "zxn";
    dma["enabled"] = true;
    dma["direction"] = "a_to_b";
    dma["a"]["address"] = "0x8000";
    dma["a"]["type"] = "memory";
    dma["b"]["address"] = "0x00FE";
    dma["b"]["type"] = "io";
    dma["burst"] = "burst";
    dma["counter"] = 4;
    dma["block_length"] = 256;
    dma["status"] = "0x3B";
    _caller->routes["GET /api/v1/emulator/emu-1/state/next/dma"] = {200, dma};
    Json::Value ports;
    ports["available"] = true;
    ports["enable_word"]["value"] = "0xFFFFFFDF";
    ports["describe"]["port"] = "0x006B";
    ports["describe"]["access"] = "write";
    ports["describe"]["device"] = "DMA (zxnDMA)";
    ports["describe"]["enabled"] = false;
    _caller->routes["GET /api/v1/emulator/emu-1/state/next/ports"] = {200, ports};
    Json::Value reg;
    reg["available"] = true;
    reg["reg"] = "0x07";
    reg["name"] = "CPU Speed";
    reg["value"] = "0x33";
    reg["decoded"] = "CPU speed 28 MHz";
    _caller->routes["GET /api/v1/emulator/emu-1/state/next/nextreg"] = {200, reg};
    Json::Value copper;
    copper["available"] = true;
    copper["control"]["name"] = "restart_loop";
    copper["pc"] = 2;
    copper["address"] = 10;
    copper["list_length"] = 5;
    _caller->routes["GET /api/v1/emulator/emu-1/state/next/copper"] = {200, copper};
    Json::Value sprites;
    sprites["available"] = true;
    sprites["enabled"] = true;
    sprites["visible_count"] = 3;
    sprites["sprites"].append(Json::Value(Json::objectValue));
    sprites["pattern_memory"]["non_zero_bytes"] = 266;
    sprites["flags"]["collision"] = true;
    sprites["flags"]["too_many"] = false;
    _caller->routes["GET /api/v1/emulator/emu-1/state/next/sprites"] = {200, sprites};
    Json::Value args;
    args["aspects"].append("next_dma");
    args["aspects"].append("next_ports");
    args["aspects"].append("next_nextreg");
    args["aspects"].append("next_copper");
    args["aspects"].append("next_sprites");
    mcp::ToolResult result = RunTool(*_registry, "inspect_state", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("[next_copper] restart_loop, pc 2, address 10, 5 word(s) in the list"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("[next_sprites] on, 3 visible, 1 listed, pattern memory 266 non-zero byte(s), COLLISION"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("[next_dma] zxn mode, enabled, a_to_b, A 0x8000 (memory) B 0x00FE (io), burst, counter 4/256, status 0x3B"),
              std::string::npos)
        << result.text;
    EXPECT_NE(result.text.find("[next_ports] enable word 0xFFFFFFDF, 0x006B write -> DMA (zxnDMA) (DISABLED)"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("[next_nextreg] NR0x07 CPU Speed = 0x33 (CPU speed 28 MHz)"), std::string::npos) << result.text;

    Json::Value missing;
    missing["message"] = "not a ZX Spectrum Next";
    _caller->routes["GET /api/v1/emulator/emu-1/state/next/video"] = {404, missing};
    Json::Value one;
    one["aspects"].append("next_video");
    result = RunTool(*_registry, "inspect_state", one, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("[next_video] not a ZX Spectrum Next"), std::string::npos) << result.text;
}

// The zxnDDMA core (NEXT-DDMA) adds the 'ddma' part to next_dma: the agent sees the flags, the 22-bit addresses, the 2D block and the SRAM
TEST_F(McpTools_Test, InspectState_NextDmaShowsTheZxnDdmaPart)
{
    Json::Value dma;
    dma["available"] = true;
    dma["mode"] = "zxn";
    dma["enabled"] = false;
    dma["direction"] = "a_to_b";
    dma["a"]["address"] = "0x0000";
    dma["a"]["type"] = "memory";
    dma["b"]["address"] = "0x4000";
    dma["b"]["type"] = "memory";
    dma["burst"] = "continuous";
    dma["counter"] = 0;
    dma["block_length"] = 0;
    dma["status"] = "0x3A";
    dma["zxnddma"] = true;
    Json::Value& d = dma["ddma"];
    d["physical"] = true;
    d["two_d"] = true;
    d["transparent"] = true;
    d["fill"] = false;
    d["layer2_xy"] = false;
    d["hidden"] = false;
    d["src"] = "0x090000";
    d["dst"] = "0x064000";
    d["row_length"] = 16;
    d["rows"] = 8;
    d["row"] = 0;
    d["column"] = 0;
    d["stride_a"] = 16;
    d["stride_b"] = 256;
    d["transparent_value"] = "0xE3";
    d["sram"]["board"] = "issue4";
    d["sram"]["range"] = "0x000000-0x1FFFFF";
    _caller->routes["GET /api/v1/emulator/emu-1/state/next/dma"] = {200, dma};
    Json::Value args;
    args["aspects"].append("next_dma");
    mcp::ToolResult result = RunTool(*_registry, "inspect_state", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("[next_dma] zxnDDMA physical+two_d+transparent, src 0x090000 dst 0x064000, 2D 16x8 at row 0 column 0, "
                               "strides 16/256, transparent 0xE3, SRAM 0x000000-0x1FFFFF (issue4)"),
              std::string::npos)
        << result.text;
}

TEST_F(McpTools_Test, InspectState_SchemaListsTheNextReportAspectsAndParameters)
{
    const mcp::ToolDefinition* tool = _registry->Find("inspect_state");
    ASSERT_NE(tool, nullptr);
    const Json::Value& schema = tool->inputSchema;
    std::string aspects;
    for (const Json::Value& a : schema["properties"]["aspects"]["items"]["enum"])
        aspects += a.asString() + " ";
    for (const char* aspect : {"next_dma", "next_video", "next_palette", "next_ports", "next_nextreg", "next_copper", "next_sprites", "next_pixel"})
        EXPECT_NE(aspects.find(aspect), std::string::npos) << aspect;
    for (const char* parameter : {"nr_palette", "nr_range", "nr_port", "nr_access", "nr_reg", "nr_changed", "nr_from", "nr_count", "nr_raw", "nr_all", "nr_x", "nr_y", "nr_sx"})
        EXPECT_TRUE(schema["properties"].isMember(parameter)) << parameter;
}

// ===========================================================================
// inspect_state
// ===========================================================================

TEST_F(McpTools_Test, InspectState_RegistersAspect_ReadsRegisters)
{
    Json::Value registers;
    registers["pc"] = 32768;
    _caller->routes["GET /api/v1/emulator/emu-1/registers"] = {200, registers};

    Json::Value args;
    Json::Value aspects(Json::arrayValue);
    aspects.append("registers");
    args["aspects"] = aspects;
    mcp::ToolResult result = RunTool(*_registry, "inspect_state", args, *_caller);

    ASSERT_FALSE(result.isError);
    EXPECT_TRUE(_caller->Saw("GET", "/api/v1/emulator/emu-1/registers"));
    EXPECT_TRUE(result.structured.isMember("registers"));
}

// The ide aspect's summary names the units by slot and, on a two-channel board (the Sprinter), the selected
// channel and the PLD's data latch
TEST_F(McpTools_Test, InspectState_IdeAspect_SummarizesBothSprinterChannels)
{
    Json::Value ide;
    ide["available"] = true;
    ide["scheme"] = "SPRINTER";
    ide["channels"] = 2;
    ide["selected_channel"] = "secondary";
    ide["selected"] = "master";
    ide["adapter"]["data_latch"] = 0x5A;
    ide["adapter"]["channel"] = 1;
    for (const char* slot : {"ide0.master", "ide1.master"})
    {
        Json::Value unit;
        unit["slot"] = slot;
        unit["position"] = "master";
        unit["kind"] = "disk";
        unit["medium"] = Json::Value();
        unit["task_file"]["status"] = 0x50;
        unit["command"]["name"] = "none";
        ide["units"].append(unit);
    }
    _caller->routes["GET /api/v1/emulator/emu-1/state/ide"] = {200, ide};

    Json::Value args;
    Json::Value aspects(Json::arrayValue);
    aspects.append("ide");
    args["aspects"] = aspects;
    mcp::ToolResult result = RunTool(*_registry, "inspect_state", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_TRUE(_caller->Saw("GET", "/api/v1/emulator/emu-1/state/ide"));
    EXPECT_NE(result.text.find("[ide] SPRINTER, selected secondary master, data latch #5a"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("ide1.master (disk): no medium"), std::string::npos) << result.text;
}

// The snapshot aspect asks GET /debug/snapshot for the code lines and the windows, and summarizes the moment
TEST_F(McpTools_Test, InspectState_SnapshotAspect_OneRequest)
{
    Json::Value snapshot;
    snapshot["seq"] = 42;
    snapshot["state"] = "paused";
    snapshot["consistency"] = "paused";
    snapshot["pause"]["reason"] = "breakpoint";
    snapshot["regs"]["special"]["pc"] = 0x8000;
    snapshot["time"]["frame"] = 100;
    snapshot["time"]["t"] = 1234;
    snapshot["time"]["frame_t"] = 69888;
    snapshot["disasm"].append(Json::Value(Json::objectValue));
    snapshot["memory"].append(Json::Value(Json::objectValue));
    _caller->routes["GET /api/v1/emulator/emu-1/debug/snapshot?disasm=5&memory=cpu:0x8000:16&memory=ram5:0:8"] = {200, snapshot};

    Json::Value args;
    args["aspects"].append("snapshot");
    args["count"] = 5;
    args["windows"].append("cpu:0x8000:16");
    args["windows"].append("ram5:0:8");
    mcp::ToolResult result = RunTool(*_registry, "inspect_state", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_TRUE(_caller->Saw("GET", "/api/v1/emulator/emu-1/debug/snapshot?disasm=5&memory=cpu:0x8000:16&memory=ram5:0:8"));
    EXPECT_NE(result.text.find("[snapshot] seq 42, paused (read paused), last stop breakpoint, PC=8000"), std::string::npos)
        << result.text;
    // The frame length and the global time in the text: an agent that sees only the text can time code across frames
    EXPECT_NE(result.text.find("frame 100 t 1234 of 69888 (global t 6990034)"), std::string::npos) << result.text;
    EXPECT_TRUE(result.structured.isMember("snapshot"));
}

TEST_F(McpTools_Test, InspectState_PcHistoryAspect)
{
    Json::Value history;
    history["armed"] = true;
    history["started_now"] = false;
    history["total"] = 7;
    Json::Value entry;
    entry["address"] = 0xC000;
    entry["kind"] = "ram";
    entry["page"] = 32;
    history["entries"].append(entry);
    _caller->routes["GET /api/v1/emulator/emu-1/debug/pchist?depth=4"] = {200, history};

    Json::Value args;
    args["aspects"].append("pchist");
    args["count"] = 4;
    mcp::ToolResult result = RunTool(*_registry, "inspect_state", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("[pchist] 1 of 7: C000 ram32"), std::string::npos) << result.text;
}

TEST_F(McpTools_Test, InspectState_TimelineAspect)
{
    Json::Value node;
    node["available"] = true;
    node["state"] = "paused";
    node["text"] = "MAIN  #800B in a,(#bb)\nNOW   frame 120 · T 987.5 · gap 12.5 T";
    _caller->routes["GET /api/v1/emulator/emu-1/debug/timeline?client=mcp&cpu=gs"] = {200, node};
    Json::Value args;
    args["aspects"].append("timeline");
    args["cpu"] = "gs";
    mcp::ToolResult result = RunTool(*_registry, "inspect_state", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("[timeline]\nMAIN  #800B"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("gap 12.5 T"), std::string::npos) << "the agent reads the text" << result.text;

    // No card fitted: the route's message
    Json::Value missing;
    missing["error"] = "Not Found";
    missing["message"] = "no card CPU 'ms'";
    _caller->routes["GET /api/v1/emulator/emu-1/debug/timeline?client=mcp&cpu=ms"] = {404, missing};
    args["cpu"] = "ms";
    result = RunTool(*_registry, "inspect_state", args, *_caller);
    EXPECT_NE(result.text.find("[timeline] unavailable: no card CPU 'ms'"), std::string::npos) << result.text;
}

TEST_F(McpTools_Test, InspectState_TwoAspects_FanOutToBothEndpoints)
{
    _caller->routes["GET /api/v1/emulator/emu-1"] = {200, Json::Value(Json::objectValue)};
    _caller->routes["GET /api/v1/emulator/emu-1/registers"] = {200, Json::Value(Json::objectValue)};

    Json::Value args;
    Json::Value aspects(Json::arrayValue);
    aspects.append("machine");
    aspects.append("registers");
    args["aspects"] = aspects;
    mcp::ToolResult result = RunTool(*_registry, "inspect_state", args, *_caller);

    ASSERT_FALSE(result.isError);
    EXPECT_TRUE(_caller->Saw("GET", "/api/v1/emulator/emu-1"));
    EXPECT_TRUE(_caller->Saw("GET", "/api/v1/emulator/emu-1/registers"));
}

// Sprinter (tdd-integration §3): the aspects sprinter / sprinter_ports / sprinter_text read
// /state/sprinter, /state/sprinter/ports and /state/sprinter/text; the summary names the PLD,
// the windows, the table rows and the screen lines; a 404 (another machine) is "unavailable"
TEST_F(McpTools_Test, InspectState_SprinterAspects_ReadTheSprinterEndpoints)
{
    Json::Value state;
    state["available"] = true;
    state["pld"]["state"] = "configured";
    state["pld"]["module"] = "Standard";
    state["decoder"]["map"] = 0;
    state["decoder"]["dos"] = false;
    state["clock"]["mhz"] = "21";
    state["frame"]["lines"] = 320;
    state["video"]["picture_mode"] = "text, 80 columns";
    Json::Value window;
    window["window"] = 0;
    window["kind"] = "ROM";
    window["page_hex"] = "0x08";
    state["windows"].append(window);
    _caller->routes["GET /api/v1/emulator/emu-1/state/sprinter"] = {200, state};

    Json::Value ports;
    ports["available"] = true;
    ports["map"] = 0;
    ports["dos"] = true;
    ports["pn5"] = false;
    Json::Value row;
    row["code"] = "0x2B";
    row["direction"] = "w";
    row["pattern"] = "001x xxxx 101x x100";
    row["name"] = "IdePrimary";
    ports["rows"].append(row);
    _caller->routes["GET /api/v1/emulator/emu-1/state/sprinter/ports"] = {200, ports};

    Json::Value text;
    text["available"] = true;
    text["text_squares"] = 640;
    text["mode_page"] = 1;
    Json::Value line;
    line["text"] = "B:\\>";
    text["lines"].append(line);
    _caller->routes["GET /api/v1/emulator/emu-1/state/sprinter/text"] = {200, text};

    Json::Value args;
    args["aspects"].append("sprinter");
    args["aspects"].append("sprinter_ports");
    args["aspects"].append("sprinter_text");
    mcp::ToolResult result = RunTool(*_registry, "inspect_state", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_EQ(result.structured["sprinter"]["pld"]["module"].asString(), "Standard");
    EXPECT_EQ(result.structured["sprinter_ports"]["rows"][0]["name"].asString(), "IdePrimary");
    EXPECT_NE(result.text.find("[sprinter] PLD configured (Standard), map 0, DOS off, 21 MHz, 320 lines, text, 80 columns"),
              std::string::npos)
        << result.text;
    EXPECT_NE(result.text.find("window 0: ROM 0x08"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("0x2B w 001x xxxx 101x x100  IdePrimary"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("[sprinter_text] 640 text squares, mode page 1"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("B:\\>"), std::string::npos) << result.text;
}

// The video / palette / ring aspects (automation audit G3, G4, G10): the map, the palettes and the ring rows in
// the summary; the accelerator and sound lines in the machine summary
TEST_F(McpTools_Test, InspectState_SprinterVideoAspects_PrintMapPalettesAndRing)
{
    Json::Value state;
    state["available"] = true;
    state["pld"]["state"] = "configured";
    state["accelerator"]["available"] = true;
    state["accelerator"]["enabled"] = true;
    state["accelerator"]["mode_name"] = "fill";
    state["accelerator"]["length"] = 32;
    state["accelerator"]["function"] = "plain";
    state["accelerator"]["blocked"] = false;
    state["accelerator"]["operations"] = 7;
    state["sound"]["covox_blaster"]["mode"] = "covox-blaster";
    state["sound"]["covox_blaster"]["bits"] = 16;
    state["sound"]["covox_blaster"]["stereo"] = true;
    state["sound"]["covox_blaster"]["rate_hz"] = 31250.0;
    state["sound"]["covox_blaster"]["play_index"] = "0x40";
    state["sound"]["covox_blaster"]["write_index"] = "0xC0";
    state["sound"]["covox_blaster"]["int_pending"] = true;
    state["sound"]["covox_blaster"]["dac_left"] = "0x8000";
    state["sound"]["covox_blaster"]["dac_right"] = "0x8000";
    state["sound"]["ay"]["stereo"] = "ABC";
    _caller->routes["GET /api/v1/emulator/emu-1/state/sprinter"] = {200, state};

    Json::Value video;
    video["available"] = true;
    video["mode_page"] = 1;
    video["displayed"] = true;
    video["rgmod"] = "0x01";
    video["hold"]["value"] = "0x77";
    video["frame"]["lines"] = 320;
    video["port_y"] = "0x00";
    video["palettes_used"].append(4);
    video["legend"] = "G graphics 320";
    video["map"].append("tttt");
    _caller->routes["GET /api/v1/emulator/emu-1/state/sprinter/video?squares=0"] = {200, video};

    Json::Value palette;
    palette["available"] = true;
    palette["selection"] = "used by the picture";
    Json::Value p;
    p["k"] = 4;
    p["role"] = "text paper";
    p["rgb_row"] = "000000 0000AA";
    palette["palettes"].append(p);
    _caller->routes["GET /api/v1/emulator/emu-1/state/sprinter/palette"] = {200, palette};

    Json::Value ring;
    ring["available"] = true;
    ring["mode"] = "covox-blaster";
    ring["play_index"] = "0x40";
    ring["write_index"] = "0xC0";
    ring["rows"].append("00: 8000");
    _caller->routes["GET /api/v1/emulator/emu-1/state/sprinter/sound/ring"] = {200, ring};

    Json::Value args;
    args["aspects"].append("sprinter");
    args["aspects"].append("sprinter_video");
    args["aspects"].append("sprinter_palette");
    args["aspects"].append("sprinter_sound_ring");
    mcp::ToolResult result = RunTool(*_registry, "inspect_state", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("accelerator enabled, mode fill, length 32, plain, 7 operations"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("sound: CBL 16-bit stereo 31250 Hz, ring play 0x40 / write 0xC0, INT pending"), std::string::npos)
        << result.text;
    EXPECT_NE(result.text.find("[sprinter_video] page 1, RGMOD 0x01, HOLD 0x77, 320 lines, PORT_Y 0x00, palettes 4"),
              std::string::npos)
        << result.text;
    EXPECT_NE(result.text.find("\n  tttt"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("4 text paper: 000000 0000AA"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("[sprinter_sound_ring] covox-blaster, play 0x40, write 0xC0"), std::string::npos) << result.text;
}

// Generic aspects of the automation audit (G5, G6, G13) and sprinter_bios (G11): each reads its endpoint and
// prints a summary
TEST_F(McpTools_Test, InspectState_RegionChangesMixerBios_ReadTheirEndpoints)
{
    Json::Value region;
    region["available"] = true;
    region["region"] = "vram";
    region["offset"] = "0x00010";
    region["length"] = 2;
    region["hex"] = "ABCD";
    _caller->routes["GET /api/v1/emulator/emu-1/memory/region/vram?offset=16&length=2&format=hex"] = {200, region};

    Json::Value changes;
    changes["running"] = false;
    Json::Value frame;
    frame["frame"] = 7;
    frame["current"] = true;
    frame["partial"] = false;
    frame["tables"]["palette"]["count"] = 3;
    frame["tables"]["mode_table"]["count"] = 0;
    Json::Value write;
    write["t"] = 100;
    write["line"] = 0;
    write["t_in_line"] = 100;
    write["pc"] = "0x8123";
    write["changes"]["rgmod"] = "0x00 -> 0x01";
    frame["writes"].append(write);
    changes["frames"].append(frame);
    _caller->routes["GET /api/v1/emulator/emu-1/video/changes"] = {200, changes};

    Json::Value mixer;
    mixer["master"]["muted"] = false;
    Json::Value device;
    device["source"] = "covox";
    device["name"] = "COVOX";
    device["muted"] = true;
    device["solo"] = false;
    device["volume"] = 1.0;
    device["peak"] = 0.0;
    device["active"] = false;
    mixer["devices"].append(device);
    _caller->routes["GET /api/v1/emulator/emu-1/audio/mixer"] = {200, mixer};

    Json::Value bios;
    bios["available"] = true;
    bios["loaded"] = "sp2k-3.04.rom";
    bios["rom_file"] = "rom/sprinter/sp2k-3.04.rom";
    bios["reload_pending"] = false;
    bios["known_issues"].append("the floppy driver returns with IY changed");
    bios["options"]["fast_start"] = false;
    bios["options"]["accel_int_suspend"] = false;
    _caller->routes["GET /api/v1/emulator/emu-1/state/sprinter/bios"] = {200, bios};

    Json::Value args;
    for (const char* aspect : {"memory_region", "video_changes", "audio_mixer", "sprinter_bios"})
        args["aspects"].append(aspect);
    args["address"] = 16;
    args["size"] = 2;
    mcp::ToolResult result = RunTool(*_registry, "inspect_state", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("[memory_region] vram 0x00010, 2 bytes"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("00010: AB CD"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("frame 7 (current): 1 latch changes, palette writes 3"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("PC 0x8123: rgmod 0x00 -> 0x01"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("covox (COVOX): muted"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("[sprinter_bios] loaded sp2k-3.04.rom"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("KNOWN ISSUE: the floppy driver returns with IY changed"), std::string::npos) << result.text;
}

TEST_F(McpTools_Test, InspectState_SprinterAspect_OtherMachineIsUnavailable)
{
    Json::Value notFound;
    notFound["message"] = "Not a Sprinter machine";
    _caller->routes["GET /api/v1/emulator/emu-1/state/sprinter"] = {404, notFound};

    Json::Value args;
    args["aspects"].append("sprinter");
    mcp::ToolResult result = RunTool(*_registry, "inspect_state", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_FALSE(result.structured["sprinter"]["available"].asBool());
    EXPECT_NE(result.text.find("[sprinter] Not a Sprinter machine"), std::string::npos) << result.text;
}

// TD-3 Phase 1: the memory_map aspect hits GET /memory/map with the
// view/min_run/max_blocks args and the summary names the model + blocks
TEST_F(McpTools_Test, InspectState_MemoryMapAspect_FetchesSparseMap)
{
    Json::Value block;
    block["address"] = "0x0000";
    block["type"] = "rom0";
    block["status"] = "data";
    block["size"] = 16384;
    block["non_zero"] = 16384;
    block["hash"] = "00ABCDEF12345678";
    Json::Value mapBody;
    mapBody["model"] = "Spectrum 48K";
    mapBody["view"] = "address";
    mapBody["total_size"] = 65536;
    mapBody["non_zero_bytes"] = 16384;
    mapBody["block_count"] = 1;
    mapBody["blocks"] = Json::Value(Json::arrayValue);
    mapBody["blocks"].append(block);
    _caller->routes["GET /api/v1/emulator/emu-1/memory/map?view=address&min_run=64&max_blocks=48"] = {200, mapBody};

    Json::Value args;
    Json::Value aspects(Json::arrayValue);
    aspects.append("memory_map");
    args["aspects"] = aspects;
    mcp::ToolResult result = RunTool(*_registry, "inspect_state", args, *_caller);

    ASSERT_FALSE(result.isError);
    EXPECT_TRUE(_caller->Saw("GET", "/api/v1/emulator/emu-1/memory/map?view=address&min_run=64&max_blocks=48"));
    ASSERT_TRUE(result.structured.isMember("memory_map"));
    EXPECT_EQ(result.structured["memory_map"]["block_count"].asUInt(), 1u);
    EXPECT_NE(result.text.find("[memory_map] Spectrum 48K address view: 1 block(s)"), std::string::npos)
        << "text was: " << result.text;
    EXPECT_NE(result.text.find("rom0 data, size 16384"), std::string::npos) << "text was: " << result.text;
}

// OCR-01 (ZF6 mastering, MCP-01): the text part carries the whole screen - all 24 lines, no "..." cut at 200 chars
TEST_F(McpTools_Test, InspectState_ScreenOcr_TextHasAllLines)
{
    std::string screen;
    for (int row = 0; row < 24; row++)
        screen += "LINE " + std::to_string(row) + std::string(32 - 5 - std::to_string(row).size(), 'x') + "\n";
    Json::Value body;
    body["text"] = screen;
    body["rows"] = 24;
    _caller->routes["GET /api/v1/emulator/emu-1/capture/ocr"] = {200, body};

    Json::Value args;
    args["aspects"] = Json::Value(Json::arrayValue);
    args["aspects"].append("screen_ocr");
    mcp::ToolResult result = RunTool(*_registry, "inspect_state", args, *_caller);

    ASSERT_FALSE(result.isError);
    EXPECT_NE(result.text.find("LINE 0"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("LINE 23"), std::string::npos) << result.text;
    EXPECT_EQ(result.text.find("..."), std::string::npos) << result.text;
    EXPECT_EQ(result.text.find("truncated"), std::string::npos) << result.text;

    // A text bigger than the cap says so and where the rest is
    body["text"] = std::string(5000, 'A');
    _caller->routes["GET /api/v1/emulator/emu-1/capture/ocr"] = {200, body};
    result = RunTool(*_registry, "inspect_state", args, *_caller);
    EXPECT_NE(result.text.find("(truncated; response_format \"json\" gives the full text, screen_ocr.text)"), std::string::npos);
}

// OCR-02 / OCR-03 / OCR-04: the menu bar row gets "> " (the others "  "), inverse rows and the shadow screen are named
TEST_F(McpTools_Test, InspectState_ScreenOcr_MarksHighlightInverseAndShadow)
{
    Json::Value body;
    body["text"] = "TITLE\nTape Loader\n128 BASIC\n";
    body["rows"] = 3;
    body["screen_page"] = 7;
    body["highlighted_rows"].append(1);
    Json::Value cells;
    cells["row"] = 2;
    cells["cols"].append(0);
    body["inverse"].append(cells);
    _caller->routes["GET /api/v1/emulator/emu-1/capture/ocr"] = {200, body};

    Json::Value args;
    args["aspects"] = Json::Value(Json::arrayValue);
    args["aspects"].append("screen_ocr");
    mcp::ToolResult result = RunTool(*_registry, "inspect_state", args, *_caller);

    ASSERT_FALSE(result.isError);
    EXPECT_NE(result.text.find("[screen_ocr]\n  TITLE\n> Tape Loader\n  128 BASIC"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("(the shadow screen: page 7)"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("(inverse text on row 2)"), std::string::npos) << result.text;

    // No highlighted row: the text stays as it is
    body.removeMember("highlighted_rows");
    body.removeMember("inverse");
    body["screen_page"] = 5;
    _caller->routes["GET /api/v1/emulator/emu-1/capture/ocr"] = {200, body};
    result = RunTool(*_registry, "inspect_state", args, *_caller);
    EXPECT_NE(result.text.find("[screen_ocr]\nTITLE\nTape Loader"), std::string::npos) << result.text;
    EXPECT_EQ(result.text.find("shadow"), std::string::npos) << result.text;
}

// TD-3: the memory aspect forwards format=hexdump by default (~80% token cut)
TEST_F(McpTools_Test, InspectState_MemoryAspect_DefaultsToHexdump)
{
    Json::Value memBody;
    memBody["address"] = 0;
    memBody["length"] = 64;
    memBody["format"] = "hexdump";
    memBody["hexdump"] = "0x0000: 3E 21 00  |..!|\n";
    _caller->routes["GET /api/v1/emulator/emu-1/memory/0?len=64&format=hexdump"] = {200, memBody};

    Json::Value args;
    Json::Value aspects(Json::arrayValue);
    aspects.append("memory");
    args["aspects"] = aspects;
    args["address"] = 0;
    mcp::ToolResult result = RunTool(*_registry, "inspect_state", args, *_caller);

    ASSERT_FALSE(result.isError);
    EXPECT_TRUE(_caller->Saw("GET", "/api/v1/emulator/emu-1/memory/0?len=64&format=hexdump"));
    EXPECT_NE(result.text.find("0x0000: 3E 21 00"), std::string::npos) << "text was: " << result.text;
}

// TD-3: the stack aspect still machine-parses data[] via format=full after
// the hexdump default flip on /memory/{addr}
TEST_F(McpTools_Test, InspectState_StackAspect_RequestsFullFormat)
{
    Json::Value registers;
    registers["special"]["sp"] = 0xFF40;
    _caller->routes["GET /api/v1/emulator/emu-1/registers"] = {200, registers};

    Json::Value memory;
    memory["data"] = Json::Value(Json::arrayValue);
    memory["data"].append(0x34);
    memory["data"].append(0x12);
    _caller->routes["GET /api/v1/emulator/emu-1/memory/65344?len=32&format=full"] = {200, memory};

    Json::Value args;
    Json::Value aspects(Json::arrayValue);
    aspects.append("stack");
    args["aspects"] = aspects;
    mcp::ToolResult result = RunTool(*_registry, "inspect_state", args, *_caller);

    ASSERT_FALSE(result.isError);
    EXPECT_TRUE(_caller->Saw("GET", "/api/v1/emulator/emu-1/memory/65344?len=32&format=full"));
    ASSERT_TRUE(result.structured.isMember("stack"));
    ASSERT_TRUE(result.structured["stack"]["words"].isArray());
    ASSERT_EQ(result.structured["stack"]["words"].size(), 1u);
    EXPECT_EQ(result.structured["stack"]["words"][0]["value"].asUInt(), 0x1234u);
}

TEST_F(McpTools_Test, InspectState_DeviceAspects_FetchOverviewAndChips)
{
    // audio_fm: overview, then every chip's full report; fdc: one endpoint.
    // The summaries name the keyed channel and the controller state.
    Json::Value fmOverview;
    fmOverview["available"] = true;
    fmOverview["board"]["selected_chip"] = 1;
    fmOverview["board"]["fm_enabled"] = true;
    fmOverview["chips"] = Json::Value(Json::arrayValue);
    fmOverview["chips"].append(Json::Value(Json::objectValue));
    fmOverview["chips"].append(Json::Value(Json::objectValue));
    Json::Value chip0;
    chip0["mode"]["channel3_mode"] = "extended";
    chip0["keyed_channels"] = 1;
    chip0["sounding_channels"] = 1;
    Json::Value ch;
    ch["sounding"] = true;
    ch["key_on"] = true;
    ch["key_on_mask"] = 8;
    ch["algorithm"] = 7;
    ch["frequency_hz"] = 228.5;
    chip0["channels"] = Json::Value(Json::arrayValue);
    chip0["channels"].append(Json::Value(Json::objectValue));
    chip0["channels"].append(Json::Value(Json::objectValue));
    chip0["channels"].append(ch);
    Json::Value chip1 = chip0;
    chip1["keyed_channels"] = 0;
    chip1["sounding_channels"] = 0;
    chip1["channels"][2]["sounding"] = false;
    chip1["channels"][2]["key_on"] = false;
    _caller->routes["GET /api/v1/emulator/emu-1/state/audio/fm"] = {200, fmOverview};
    _caller->routes["GET /api/v1/emulator/emu-1/state/audio/fm/0"] = {200, chip0};
    _caller->routes["GET /api/v1/emulator/emu-1/state/audio/fm/1"] = {200, chip1};

    Json::Value fdc;
    fdc["available"] = true;
    fdc["fsm_state"] = "S_IDLE";
    fdc["last_command"] = "restore";
    fdc["registers"]["status"] = 0x24;
    fdc["registers"]["track"] = 0;
    fdc["registers"]["sector"] = 1;
    fdc["selected_drive"] = 0;
    fdc["side"] = 0;
    fdc["density"] = "MFM";
    Json::Value driveA;
    driveA["present"] = true;
    driveA["inserted"] = true;
    driveA["letter"] = "A";
    driveA["path"] = "/tmp/disk.trd";
    driveA["track"] = 3;
    driveA["motor_on"] = true;
    driveA["write_protected"] = false;
    fdc["drives"] = Json::Value(Json::arrayValue);
    fdc["drives"].append(driveA);
    _caller->routes["GET /api/v1/emulator/emu-1/state/fdc"] = {200, fdc};

    Json::Value args;
    Json::Value aspects(Json::arrayValue);
    aspects.append("audio_fm");
    aspects.append("fdc");
    args["aspects"] = aspects;
    mcp::ToolResult result = RunTool(*_registry, "inspect_state", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_TRUE(_caller->Saw("GET", "/api/v1/emulator/emu-1/state/audio/fm"));
    EXPECT_TRUE(_caller->Saw("GET", "/api/v1/emulator/emu-1/state/audio/fm/0"));
    EXPECT_TRUE(_caller->Saw("GET", "/api/v1/emulator/emu-1/state/audio/fm/1"));
    EXPECT_TRUE(_caller->Saw("GET", "/api/v1/emulator/emu-1/state/fdc"));
    ASSERT_TRUE(result.structured.isMember("audio_fm"));
    EXPECT_EQ(result.structured["audio_fm"]["chip_details"].size(), 2u);
    EXPECT_EQ(result.structured["audio_fm"]["chip_details"][0]["keyed_channels"].asUInt(), 1u);
    ASSERT_TRUE(result.structured.isMember("fdc"));
    EXPECT_EQ(result.structured["fdc"]["fsm_state"].asString(), "S_IDLE");
    EXPECT_NE(result.text.find("[audio_fm] board chip 1, FM on"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("ch2 key-on mask 8 alg 7 228.5 Hz"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("[fdc] S_IDLE, last restore"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("A: /tmp/disk.trd track 3 motor on"), std::string::npos) << result.text;
}

// The MGT +D after a reset has no drive on the select lines (selected_drive -1): the call answers (an unsigned read of
// -1 threw in the formatter and the request never answered), the text says "drive none", names the controller and
// shows the autostart
TEST_F(McpTools_Test, InspectState_FdcWithNoDriveSelected)
{
    Json::Value fdc;
    fdc["available"] = true;
    fdc["controller"] = "WD1772 (MGT +D)";
    fdc["fsm_state"] = "S_IDLE";
    fdc["last_command"] = "restore";
    fdc["registers"]["status"] = 0;
    fdc["registers"]["track"] = 0;
    fdc["registers"]["sector"] = 1;
    fdc["selected_drive"] = -1;
    fdc["side"] = 0;
    fdc["density"] = "MFM";
    fdc["drives"] = Json::Value(Json::arrayValue);
    fdc["autostart"]["plan"] = "run+load";
    fdc["autostart"]["basic"] = "48";
    fdc["autostart"]["command"] = "LOAD d1\"CONFIG\"";
    fdc["autostart"]["active"] = true;
    fdc["autostart"]["stage"] = "run";
    fdc["autostart"]["message"] = "";
    Json::Value step;
    step["step"] = "reset";
    step["frame"] = 0;
    fdc["autostart"]["steps"].append(step);
    _caller->routes["GET /api/v1/emulator/emu-1/state/fdc"] = {200, fdc};

    Json::Value args;
    args["aspects"] = Json::Value(Json::arrayValue);
    args["aspects"].append("fdc");
    mcp::ToolResult result = RunTool(*_registry, "inspect_state", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("[fdc] WD1772 (MGT +D): S_IDLE, last restore, status 0 track 0 sector 1, drive none side 0, MFM"),
              std::string::npos) << result.text;
    EXPECT_NE(result.text.find("autostart run+load, 48 BASIC, LOAD d1\"CONFIG\", running (stage run); steps reset @0"),
              std::string::npos) << result.text;
}

// device_history: read goes to /history/{device}?last=N and answers with the stats line and one line per record;
// config posts only the fields given
TEST_F(McpTools_Test, DeviceHistory_ReadAndConfig)
{
    Json::Value reply;
    reply["device"] = "beta128";
    reply["what"] = "FDC commands";
    reply["mode"] = "ring";
    reply["limit"] = 64;
    reply["written"] = 3;
    reply["kept"] = 3;
    reply["dropped"] = 0;
    Json::Value record;
    record["name"] = "Seek";
    record["track"] = 20;
    reply["records"].append(record);
    _caller->routes["GET /api/v1/emulator/emu-1/history/beta128?last=5"] = {200, reply};
    _caller->routes["POST /api/v1/emulator/emu-1/history/beta128/config"] = {200, reply};

    Json::Value args;
    args["action"] = "read";
    args["device"] = "beta128";
    args["last"] = 5;
    mcp::ToolResult result = RunTool(*_registry, "device_history", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("beta128 (FDC commands): ring limit 64, written 3, kept 3, dropped 0"), std::string::npos)
        << result.text;
    EXPECT_NE(result.text.find("name=Seek track=20"), std::string::npos) << result.text;

    Json::Value config;
    config["action"] = "config";
    config["device"] = "beta128";
    config["mode"] = "capture";
    result = RunTool(*_registry, "device_history", config, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_TRUE(_caller->Saw("POST", "/api/v1/emulator/emu-1/history/beta128/config"));

    Json::Value missing;
    missing["action"] = "read";
    EXPECT_TRUE(RunTool(*_registry, "device_history", missing, *_caller).isError);
}

// device_history read with since: forwarded as a query parameter, and the text shows next_since, missed and each
// record's seq (an agent may see only the text)
TEST_F(McpTools_Test, DeviceHistory_ReadSince)
{
    Json::Value reply;
    reply["device"] = "zxbus.1";
    reply["what"] = "GS host traffic";
    reply["mode"] = "ring";
    reply["limit"] = 4;
    reply["written"] = 9;
    reply["kept"] = 4;
    reply["dropped"] = 5;
    reply["next_since"] = 7;
    reply["missed"] = 2;
    reply["restarted"] = false;
    Json::Value record;
    record["seq"] = 6;
    record["value"] = 60;
    reply["records"].append(record);
    record["seq"] = 7;
    record["value"] = 70;
    reply["records"].append(record);
    _caller->routes["GET /api/v1/emulator/emu-1/history/zxbus.1?last=2&since=3"] = {200, reply};

    Json::Value args;
    args["action"] = "read";
    args["device"] = "zxbus.1";
    args["last"] = 2;
    args["since"] = 3;
    mcp::ToolResult result = RunTool(*_registry, "device_history", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("next_since 7, missed 2"), std::string::npos) << result.text;
    EXPECT_EQ(result.text.find("restarted"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("  seq=6 value=60"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("  seq=7 value=70"), std::string::npos) << result.text;

    reply["restarted"] = true;
    _caller->routes["GET /api/v1/emulator/emu-1/history/zxbus.1?last=32&since=99"] = {200, reply};
    args.removeMember("last");
    args["since"] = 99;
    result = RunTool(*_registry, "device_history", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("restarted"), std::string::npos) << result.text;
}

TEST_F(McpTools_Test, InspectState_ContentionAspect)
{
    Json::Value contention;
    contention["available"] = true;
    contention["rule"] = "ula48";
    contention["applicable"] = true;
    contention["switch"] = "on";
    contention["effective"] = true;
    contention["memory_interface"] = "debug_contended";
    contention["io_rule"] = "ula48";
    contention["slots"] = Json::Value(Json::arrayValue);
    for (int slot = 0; slot < 4; slot++)
    {
        Json::Value n;
        n["slot"] = slot;
        n["contended"] = slot == 1;
        contention["slots"].append(n);
    }
    contention["statistics"]["last_frame"]["accesses"] = 1200;
    contention["statistics"]["last_frame"]["wait_t"] = 3400;
    _caller->routes["GET /api/v1/emulator/emu-1/state/contention"] = {200, contention};

    Json::Value args;
    Json::Value aspects(Json::arrayValue);
    aspects.append("contention");
    args["aspects"] = aspects;
    mcp::ToolResult result = RunTool(*_registry, "inspect_state", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_TRUE(_caller->Saw("GET", "/api/v1/emulator/emu-1/state/contention"));
    ASSERT_TRUE(result.structured.isMember("contention"));
    EXPECT_EQ(result.structured["contention"]["rule"].asString(), "ula48");
    EXPECT_NE(result.text.find("[contention] rule ula48, switch on, in effect, interface debug_contended, io ula48, slots - C - -"),
              std::string::npos)
        << result.text;
    EXPECT_NE(result.text.find("last frame 1200 contended accesses, 3400 T waited"), std::string::npos) << result.text;
}

TEST_F(McpTools_Test, InspectState_InterruptsAspect)
{
    Json::Value report;
    report["available"] = true;
    report["tracking"] = "ula";
    report["raised"] = 50;
    report["accepted"] = 48;
    report["retriggered"] = 3;
    report["missed"] = 2;
    report["missed_by_reason"]["di"] = 1;
    report["missed_by_reason"]["di_halt"] = 0;
    report["missed_by_reason"]["ei_shadow"] = 0;
    report["missed_by_reason"]["iff1_set"] = 0;
    report["missed_by_reason"]["nmi"] = 1;
    report["masked"] = 0;
    report["latency"]["min"] = 1;
    report["latency"]["max"] = 23;
    _caller->routes["GET /api/v1/emulator/emu-1/state/interrupts"] = {200, report};

    Json::Value args;
    Json::Value aspects(Json::arrayValue);
    aspects.append("interrupts");
    args["aspects"] = aspects;
    mcp::ToolResult result = RunTool(*_registry, "inspect_state", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_TRUE(_caller->Saw("GET", "/api/v1/emulator/emu-1/state/interrupts"));
    EXPECT_EQ(result.structured["interrupts"]["missed"].asUInt(), 2u);
    EXPECT_NE(result.text.find("[interrupts] ula: raised 50, accepted 48, retriggered 3, missed 2 (di 1, di_halt 0, "
                               "ei_shadow 0, iff1_set 0, nmi 1), masked 0, latency 1..23 T"),
              std::string::npos)
        << result.text;
}

TEST_F(McpTools_Test, Plan_RunForwardsThePlanAndAnswersTheReportText)
{
    Json::Value report;
    report["ok"] = false;
    report["failed_step"] = 2;
    report["text"] = "plan failed at step 2 (expect): 3 < 3 does not hold";
    _caller->routes["POST /api/v1/emulator/emu-1/plan/run"] = {200, report};

    Json::Value args;
    args["action"] = "run";
    args["plan"]["version"] = 1;
    args["plan"]["steps"][0]["op"] = "read_regs";
    args["out"] = "/tmp/r.json";
    mcp::ToolResult result = RunTool(*_registry, "plan", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text << " (a failed plan is a report, not a tool error)";
    EXPECT_EQ(result.text, report["text"].asString());
    EXPECT_EQ(result.structured["failed_step"].asInt(), 2);
    ASSERT_FALSE(_caller->calls.empty());
    const auto& call = _caller->calls.back();
    EXPECT_EQ(call.path, "/api/v1/emulator/emu-1/plan/run");
    EXPECT_EQ(call.body["plan"]["steps"][0]["op"].asString(), "read_regs");
    EXPECT_EQ(call.body["out"].asString(), "/tmp/r.json");

    Json::Value refused;
    refused["ok"] = false;
    refused["text"] = "plan not run: unknown symbol 'X'";
    _caller->routes["POST /api/v1/emulator/emu-1/plan/validate"] = {400, refused};
    Json::Value validate;
    validate["action"] = "validate";
    validate["path"] = "plan.json";
    result = RunTool(*_registry, "plan", validate, *_caller);
    EXPECT_TRUE(result.isError);
    EXPECT_NE(result.text.find("unknown symbol"), std::string::npos) << result.text;
    EXPECT_FALSE(_caller->calls.back().body.isMember("out"));

    Json::Value both = validate;
    both["plan"]["steps"][0]["op"] = "read_regs";
    const size_t before = _caller->calls.size();
    result = RunTool(*_registry, "plan", both, *_caller);
    EXPECT_TRUE(result.isError) << "plan and path together";
    EXPECT_EQ(_caller->calls.size(), before) << "refused before any call";
}

TEST_F(McpTools_Test, Invariants_LoadPostsTheRulesAndViolationsPolls)
{
    Json::Value loaded;
    loaded["armed"] = true;
    loaded["text"] = "Invariants loaded. Invariants from inline: 1 rule(s), 0 violation(s)";
    _caller->routes["POST /api/v1/emulator/emu-1/invariants/load"] = {200, loaded};
    Json::Value args;
    args["action"] = "load";
    args["rules"]["version"] = 1;
    args["rules"]["rules"][0]["kind"] = "readonly";
    args["rules"]["rules"][0]["ranges"][0] = "$8000-$9FFF";
    mcp::ToolResult result = RunTool(*_registry, "invariants", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_EQ(result.text, loaded["text"].asString());
    ASSERT_FALSE(_caller->calls.empty());
    EXPECT_EQ(_caller->calls.back().path, "/api/v1/emulator/emu-1/invariants/load");
    EXPECT_EQ(_caller->calls.back().body["rules"]["rules"][0]["kind"].asString(), "readonly");

    Json::Value records;
    records["next"] = 3;
    records["text"] = "3 violation(s):";
    _caller->routes["GET /api/v1/emulator/emu-1/invariants/violations?since=1&limit=2"] = {200, records};
    Json::Value poll;
    poll["action"] = "violations";
    poll["since"] = 1;
    poll["limit"] = 2;
    result = RunTool(*_registry, "invariants", poll, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_EQ(result.structured["next"].asInt(), 3);

    Json::Value refused;
    refused["error"] = "Bad Request";
    refused["message"] = "inline: rules[0]: kind must be readonly, exec_only_in, sp_within or write_before_read";
    _caller->routes["POST /api/v1/emulator/emu-1/invariants/load"] = {400, refused};
    result = RunTool(*_registry, "invariants", args, *_caller);
    EXPECT_TRUE(result.isError);
    EXPECT_NE(result.text.find("kind must be"), std::string::npos) << result.text;

    Json::Value neither;
    neither["action"] = "load";
    const size_t before = _caller->calls.size();
    result = RunTool(*_registry, "invariants", neither, *_caller);
    EXPECT_TRUE(result.isError) << "load needs rules or file";
    EXPECT_EQ(_caller->calls.size(), before) << "refused before any call";
}

TEST_F(McpTools_Test, Peephole_StartPostsTheSettingsAndReportQueries)
{
    Json::Value started;
    started["active"] = true;
    started["text"] = "Peephole analyzer started.";
    _caller->routes["POST /api/v1/emulator/emu-1/peephole/start"] = {200, started};
    Json::Value args;
    args["action"] = "start";
    args["max_sites"] = 4096;
    args["replay"] = true;
    args["profile"] = "speed";
    mcp::ToolResult result = RunTool(*_registry, "peephole", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_EQ(result.text, started["text"].asString());
    const auto& call = _caller->calls.back();
    EXPECT_EQ(call.path, "/api/v1/emulator/emu-1/peephole/start");
    EXPECT_EQ(call.body["max_sites"].asInt(), 4096);
    EXPECT_TRUE(call.body["replay"].asBool());
    EXPECT_EQ(call.body["profile"].asString(), "speed");

    Json::Value report;
    report["total_findings"] = 2;
    report["text"] = "Peephole hints: 2 finding(s)";
    _caller->routes["GET /api/v1/emulator/emu-1/peephole/report?top=5&smc=true"] = {200, report};
    Json::Value read;
    read["action"] = "report";
    read["top"] = 5;
    read["smc"] = true;
    result = RunTool(*_registry, "peephole", read, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_EQ(result.structured["total_findings"].asInt(), 2);

    Json::Value refused;
    refused["error"] = "Bad Request";
    refused["message"] = "max_sites must be 256..1048576";
    _caller->routes["POST /api/v1/emulator/emu-1/peephole/start"] = {400, refused};
    result = RunTool(*_registry, "peephole", args, *_caller);
    EXPECT_TRUE(result.isError);
    EXPECT_NE(result.text.find("max_sites must be"), std::string::npos) << result.text;

    Json::Value unknown;
    unknown["action"] = "fly";
    const size_t before = _caller->calls.size();
    result = RunTool(*_registry, "peephole", unknown, *_caller);
    EXPECT_TRUE(result.isError);
    EXPECT_EQ(_caller->calls.size(), before) << "refused before any call";
}

TEST_F(McpTools_Test, Irq_StartPostsTheConfigurationAndReportQueries)
{
    Json::Value started;
    started["capture"]["active"] = true;
    started["text"] = "Interrupt event capture started.";
    _caller->routes["POST /api/v1/emulator/emu-1/irq/start"] = {200, started};
    Json::Value args;
    args["action"] = "start";
    args["events"].append("missed");
    args["events"].append("late");
    args["late_t"] = 150;
    Json::Value guard;
    guard["name"] = "busy";
    guard["at"] = "$5C78";
    args["guards"].append(guard);
    mcp::ToolResult result = RunTool(*_registry, "irq", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_EQ(result.text, started["text"].asString());
    const auto& call = _caller->calls.back();
    EXPECT_EQ(call.path, "/api/v1/emulator/emu-1/irq/start");
    EXPECT_EQ(call.body["events"].size(), 2u);
    EXPECT_EQ(call.body["late_t"].asInt(), 150);
    EXPECT_EQ(call.body["config"]["version"].asInt(), 1);
    EXPECT_EQ(call.body["config"]["guards"][0]["at"].asString(), "$5C78");

    Json::Value report;
    report["missed"] = 3;
    report["text"] = "Frame INT (ula): 50 raised";
    _caller->routes["GET /api/v1/emulator/emu-1/irq/report?top=5"] = {200, report};
    Json::Value read;
    read["action"] = "report";
    read["top"] = 5;
    result = RunTool(*_registry, "irq", read, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_EQ(result.structured["missed"].asInt(), 3);

    Json::Value refused;
    refused["error"] = "Bad Request";
    refused["message"] = "guard 'busy': unknown symbol 'X'";
    _caller->routes["POST /api/v1/emulator/emu-1/irq/start"] = {400, refused};
    result = RunTool(*_registry, "irq", args, *_caller);
    EXPECT_TRUE(result.isError);
    EXPECT_NE(result.text.find("unknown symbol"), std::string::npos) << result.text;

    Json::Value unknown;
    unknown["action"] = "fly";
    const size_t before = _caller->calls.size();
    result = RunTool(*_registry, "irq", unknown, *_caller);
    EXPECT_TRUE(result.isError);
    EXPECT_EQ(_caller->calls.size(), before) << "refused before any call";
}

TEST_F(McpTools_Test, InspectState_DeviceAspect_UnavailableIsReportedNotFatal)
{
    Json::Value err;
    err["message"] = "TurboSound slot device is not TSFM";
    _caller->routes["GET /api/v1/emulator/emu-1/state/audio/fm"] = {404, err};

    Json::Value args;
    Json::Value aspects(Json::arrayValue);
    aspects.append("audio_fm");
    args["aspects"] = aspects;
    mcp::ToolResult result = RunTool(*_registry, "inspect_state", args, *_caller);

    ASSERT_FALSE(result.isError);
    EXPECT_FALSE(result.structured["audio_fm"]["available"].asBool());
    EXPECT_NE(result.text.find("[audio_fm] TurboSound slot device is not TSFM"), std::string::npos) << result.text;
}

TEST_F(McpTools_Test, InspectState_DevicesAspect_ListsTheReportsWithTheirAspects)
{
    // The device catalog: the text names each report, its summary and the aspect that shows it
    Json::Value catalog;
    catalog["available"] = true;
    Json::Value ay;
    ay["id"] = "ay";
    ay["title"] = "AY sound chips";
    ay["summary"] = "TurboSound FM (2 x YM2203, SSG halves)";
    ay["mcp"] = "audio_ay";
    catalog["reports"].append(ay);
    Json::Value fdc;
    fdc["id"] = "fdc";
    fdc["title"] = "Disk controller";
    fdc["summary"] = "";
    fdc["mcp"] = "fdc";
    catalog["reports"].append(fdc);
    _caller->routes["GET /api/v1/emulator/emu-1/state/devices"] = {200, catalog};

    Json::Value args;
    Json::Value aspects(Json::arrayValue);
    aspects.append("devices");
    args["aspects"] = aspects;
    mcp::ToolResult result = RunTool(*_registry, "inspect_state", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_TRUE(_caller->Saw("GET", "/api/v1/emulator/emu-1/state/devices"));
    EXPECT_EQ(result.structured["devices"]["reports"].size(), 2u);
    EXPECT_NE(result.text.find("[devices] 2 reports"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("ay: AY sound chips (TurboSound FM (2 x YM2203, SSG halves)), aspect audio_ay"), std::string::npos)
        << result.text;
    EXPECT_NE(result.text.find("fdc: Disk controller, aspect fdc"), std::string::npos) << result.text;
}

TEST_F(McpTools_Test, InspectState_BoardAspect_ShowsEveryControlInTheText)
{
    // A device board (GET /debug/boards/{id}): the text names each group and each control with its value as its type
    // shows it - the agent may see only the text
    Json::Value board;
    board["id"] = "neogs";
    board["title"] = "NeoGS card hardware";
    board["available"] = true;
    Json::Value control;
    control["id"] = "gscfg0";
    control["label"] = "GSCFG0";
    control["type"] = "bits";
    control["value"] = 0x05;
    for (const char* name : {"NOROM", "RAMRO", "8CHANS", "EXPAG", "CLK0", "CLK1", "PAN4CH", "INV7B"})
        control["names"].append(name);
    Json::Value group;
    group["title"] = "Config";
    group["raw"] = "GSCFG0=#05";
    group["controls"].append(control);
    control = Json::Value();
    control["id"] = "led_on";
    control["label"] = "LED";
    control["type"] = "led";
    control["value"] = true;
    group["controls"].append(control);
    Json::Value column;
    column["groups"].append(group);
    board["columns"].append(column);
    Json::Value action;
    action["id"] = "save";
    action["title"] = "Save the flash";
    board["actions"].append(action);
    _caller->routes["GET /api/v1/emulator/emu-1/debug/boards/neogs"] = {200, board};

    Json::Value args;
    args["aspects"].append("board.neogs");
    mcp::ToolResult result = RunTool(*_registry, "inspect_state", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_TRUE(_caller->Saw("GET", "/api/v1/emulator/emu-1/debug/boards/neogs"));
    EXPECT_NE(result.text.find("Config  GSCFG0=#05"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("GSCFG0: #05 [NOROM 8CHANS]"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("LED: on"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("actions (emulator_manage board_action): save"), std::string::npos) << result.text;

    // The action goes to the board's route with its argument
    Json::Value done;
    done["board"] = "neogs_sd";
    done["action"] = "insert";
    done["arg"] = "/sd";
    done["status"] = "done";
    _caller->routes["POST /api/v1/emulator/emu-1/debug/boards/neogs_sd/actions/insert"] = {200, done};
    Json::Value manage;
    manage["action"] = "board_action";
    manage["board"] = "neogs_sd";
    manage["operation"] = "insert";
    manage["path"] = "/sd";
    result = RunTool(*_registry, "emulator_manage", manage, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("Board neogs_sd insert /sd: done"), std::string::npos) << result.text;
}

TEST_F(McpTools_Test, InspectState_GsZxDmaAspect_ForwardsLastAndSinceAndPrintsTheLines)
{
    // The NeoGS ZX-DMA trace (gs-debugger N6): last and since are the route's query, the text is the server's lines
    Json::Value trace;
    trace["available"] = true;
    trace["capturing"] = true;
    trace["rows"] = Json::Value(Json::arrayValue);
    trace["text"] = "ZX-DMA trace (NeoGS, capturing): 1 byte(s) kept, 1 shown\n  #42 f9 T1234 c5678 read  #012000 p04 "
                    "#03 wait 2 PC #8009\n";
    _caller->routes["GET /api/v1/emulator/emu-1/state/audio/gs/zxdma?last=8&since=41"] = {200, trace};

    Json::Value args;
    args["aspects"].append("audio_gs_zxdma");
    args["gs_zxdma_last"] = 8;
    args["gs_zxdma_since"] = 41;
    mcp::ToolResult result = RunTool(*_registry, "inspect_state", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_TRUE(_caller->Saw("GET", "/api/v1/emulator/emu-1/state/audio/gs/zxdma?last=8&since=41"));
    EXPECT_NE(result.text.find("[audio_gs_zxdma] ZX-DMA trace (NeoGS, capturing)"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("#012000 p04 #03 wait 2 PC #8009"), std::string::npos) << result.text;

    // No NeoGS: the server's 404 message
    Json::Value missing;
    missing["error"] = "Not Found";
    missing["message"] = "No NeoGS fitted (slots plug zxbus.next neogs)";
    _caller->routes["GET /api/v1/emulator/emu-1/state/audio/gs/zxdma"] = {404, missing};
    Json::Value plain;
    plain["aspects"].append("audio_gs_zxdma");
    result = RunTool(*_registry, "inspect_state", plain, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("[audio_gs_zxdma] No NeoGS fitted"), std::string::npos) << result.text;
}

TEST_F(McpTools_Test, InspectState_GsProfileAndEventsAspects_ForwardTheQueryAndPrintTheLines)
{
    // The card CPU's profiler and frame map (gs-debugger X9 / X2 / X20): cpu, routines, first and count go to the
    // routes' query; the text is the server's lines
    Json::Value profile;
    profile["available"] = true;
    profile["text"] = "GS profiler (ms, General Sound): on, 3 frame(s), period 428 cycles\nISR last frame: 67 / 428 avg\n";
    _caller->routes["GET /api/v1/emulator/emu-1/state/audio/gs/profile?cpu=ms&routines=5&activity=16"] = {200, profile};
    Json::Value events;
    events["available"] = true;
    events["text"] = "GS events (ms, General Sound): host frame 9, 2 periods\n  p2    INT 3-70 | dac0@12=#80\n";
    _caller->routes["GET /api/v1/emulator/emu-1/state/audio/gs/events?cpu=ms&first=2&count=1"] = {200, events};

    Json::Value args;
    args["aspects"].append("audio_gs_profile");
    args["aspects"].append("audio_gs_events");
    args["gs_cpu"] = "ms";
    args["gs_profile_routines"] = 5;
    args["gs_events_first"] = 2;
    args["gs_events_count"] = 1;
    mcp::ToolResult result = RunTool(*_registry, "inspect_state", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_TRUE(_caller->Saw("GET", "/api/v1/emulator/emu-1/state/audio/gs/profile?cpu=ms&routines=5&activity=16"));
    EXPECT_TRUE(_caller->Saw("GET", "/api/v1/emulator/emu-1/state/audio/gs/events?cpu=ms&first=2&count=1"));
    EXPECT_NE(result.text.find("[audio_gs_profile] GS profiler (ms, General Sound): on"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("ISR last frame: 67 / 428 avg"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("[audio_gs_events] GS events (ms"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("p2    INT 3-70 | dac0@12=#80"), std::string::npos) << result.text;

    // No card CPU: the server's 404 message
    Json::Value missing;
    missing["error"] = "Not Found";
    missing["message"] = "not available: the General Sound (lightweight) has no card CPU";
    _caller->routes["GET /api/v1/emulator/emu-1/state/audio/gs/profile?activity=16"] = {404, missing};
    Json::Value plain;
    plain["aspects"].append("audio_gs_profile");
    result = RunTool(*_registry, "inspect_state", plain, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("[audio_gs_profile] not available: the General Sound (lightweight) has no card CPU"),
              std::string::npos)
        << result.text;
}

TEST_F(McpTools_Test, EmulatorManage_GsProfileActions_PostControlAudioGsWithCpu)
{
    Json::Value response;
    response["action"] = "start";
    response["on"] = true;
    response["text"] = "GS profiler (ms, General Sound): started, on";
    _caller->routes["POST /api/v1/emulator/emu-1/control/audio/gs"] = {200, response};
    for (const char* action : {"gs_profile_start", "gs_profile_stop", "gs_profile_clear"})
    {
        Json::Value args;
        args["action"] = action;
        args["gs_cpu"] = "ms";
        mcp::ToolResult result = RunTool(*_registry, "emulator_manage", args, *_caller);
        ASSERT_FALSE(result.isError) << result.text;
        const auto* call = _caller->Last("POST", "/api/v1/emulator/emu-1/control/audio/gs");
        ASSERT_NE(call, nullptr);
        EXPECT_EQ(call->body["action"].asString(), std::string(action).substr(3));
        EXPECT_EQ(call->body["cpu"].asString(), "ms");
        EXPECT_NE(result.text.find("GS profiler (ms, General Sound): started"), std::string::npos) << result.text;
    }
}

TEST_F(McpTools_Test, InspectState_GsStatsAspect_ForwardsTheSectionAndBaseline)
{
    // The GS slot's statistics (gs-debugger N7): the section is the route's last part, the baseline and fresh its
    // query; the text is the server's lines, and gs_reset_counters names the baseline
    Json::Value stats;
    stats["implementation"] = "ngs";
    stats["mailbox"]["host_commands"] = 1;
    stats["text"] = "GS slot stats: ngs, frame 9, since baseline 3\nmailbox: host_commands 1\n";
    _caller->routes["GET /api/v1/emulator/emu-1/state/audio/gs/stats/mailbox?since=3&fresh=1"] = {200, stats};

    Json::Value args;
    args["aspects"].append("audio_gs_stats.mailbox");
    args["gs_stats_since"] = 3;
    args["gs_stats_fresh"] = true;
    mcp::ToolResult result = RunTool(*_registry, "inspect_state", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_TRUE(_caller->Saw("GET", "/api/v1/emulator/emu-1/state/audio/gs/stats/mailbox?since=3&fresh=1"));
    EXPECT_NE(result.text.find("[audio_gs_stats.mailbox] GS slot stats: ngs"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("mailbox: host_commands 1"), std::string::npos) << result.text;

    Json::Value baseline;
    baseline["baseline"] = 4;
    baseline["frame"] = 12;
    _caller->routes["POST /api/v1/emulator/emu-1/control/audio/gs"] = {200, baseline};
    Json::Value manage;
    manage["action"] = "gs_reset_counters";
    result = RunTool(*_registry, "emulator_manage", manage, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("GS statistics baseline 4 at frame 12"), std::string::npos) << result.text;
    EXPECT_FALSE(_caller->calls.back().body.isMember("cpu")) << "the slot's card by default";

    // The ZX-MultiSound's GS: gs_cpu goes to the body's cpu
    manage["gs_cpu"] = "ms";
    result = RunTool(*_registry, "emulator_manage", manage, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_EQ(_caller->calls.back().body["cpu"].asString(), "ms");
}

TEST_F(McpTools_Test, InspectState_MouseAspect_FetchesMouseStatus)
{
    // One endpoint; the summary names fitment, counters and the routing answer (D-2)
    Json::Value mouse;
    mouse["present"] = true;
    mouse["x"] = 31;
    mouse["y"] = 85;
    mouse["wheel_enabled"] = false;
    mouse["routing"]["ports_decoded"] = true;
    mouse["routing"]["note"] = "decoded (standard Kempston address decode)";
    _caller->routes["GET /api/v1/emulator/emu-1/mouse/status"] = {200, mouse};

    Json::Value args;
    Json::Value aspects(Json::arrayValue);
    aspects.append("mouse");
    args["aspects"] = aspects;
    mcp::ToolResult result = RunTool(*_registry, "inspect_state", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_TRUE(_caller->Saw("GET", "/api/v1/emulator/emu-1/mouse/status"));
    ASSERT_TRUE(result.structured.isMember("mouse"));
    EXPECT_EQ(result.structured["mouse"]["x"].asInt(), 31);
    EXPECT_NE(result.text.find("[mouse] fitted, x 31 y 85"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("ports decoded"), std::string::npos) << result.text;
}

TEST_F(McpTools_Test, InspectState_MouseAspect_ShadowedRoutingInSummary)
{
    // ports_decoded=false keeps the aspect successful - triage info, not an error
    Json::Value mouse;
    mouse["present"] = true;
    mouse["x"] = 0;
    mouse["y"] = 0;
    mouse["wheel_enabled"] = false;
    mouse["routing"]["ports_decoded"] = false;
    mouse["routing"]["note"] = "TR-DOS ports accessible (CF_DOSPORTS): only Beta Disk operations answer";
    _caller->routes["GET /api/v1/emulator/emu-1/mouse/status"] = {200, mouse};

    Json::Value args;
    Json::Value aspects(Json::arrayValue);
    aspects.append("mouse");
    args["aspects"] = aspects;
    mcp::ToolResult result = RunTool(*_registry, "inspect_state", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("ports shadowed"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("CF_DOSPORTS"), std::string::npos) << result.text;
}

TEST_F(McpTools_Test, InspectState_AudioAyAspect_FetchesEveryChip)
{
    Json::Value overview;
    overview["available"] = true;
    overview["description"] = "TurboSound (dual AY-3-8912)";
    overview["chips"] = Json::Value(Json::arrayValue);
    overview["chips"].append(Json::Value(Json::objectValue));
    overview["chips"].append(Json::Value(Json::objectValue));
    Json::Value chip;
    Json::Value a;
    a["name"] = "A";
    a["volume"] = 15;
    a["tone_enabled"] = true;
    a["noise_enabled"] = false;
    a["envelope_enabled"] = false;
    a["frequency_hz"] = 1003.4;
    chip["channels"] = Json::Value(Json::arrayValue);
    chip["channels"].append(a);
    // The core's register names: octal numbers, a leading blank on R0..R7 (R16 / R17 are registers 14 / 15)
    const char* names[] = {" R0 - Channel A - fine tune", " R1 - Channel A - coarse tune", " R2", " R3", " R4", " R5",
                           " R6 - Noise period", " R7 - Mixer Control Enable", "R10 - Channel A - Amplitude", "R11", "R12",
                           "R13", "R14", "R15 - Envelope shape", "R16 - I/O Port A data store", "R17"};
    for (unsigned i = 0; i < 16; i++)
        chip["registers"][names[i]] = i == 0 ? 0xFD : i == 7 ? 0x38 : i == 8 ? 15 : i == 15 ? 0xFF : 0;
    _caller->routes["GET /api/v1/emulator/emu-1/state/audio/ay"] = {200, overview};
    _caller->routes["GET /api/v1/emulator/emu-1/state/audio/ay/0"] = {200, chip};
    _caller->routes["GET /api/v1/emulator/emu-1/state/audio/ay/1"] = {200, chip};

    Json::Value args;
    Json::Value aspects(Json::arrayValue);
    aspects.append("audio_ay");
    args["aspects"] = aspects;
    mcp::ToolResult result = RunTool(*_registry, "inspect_state", args, *_caller);

    ASSERT_FALSE(result.isError);
    EXPECT_TRUE(_caller->Saw("GET", "/api/v1/emulator/emu-1/state/audio/ay/1"));
    EXPECT_EQ(result.structured["audio_ay"]["chip_details"].size(), 2u);
    EXPECT_NE(result.text.find("chip 0: A=15T@1003Hz"), std::string::npos) << result.text;
    // The register file in the text, in register order (an agent reads only the text)
    EXPECT_NE(result.text.find("R0-R15 hex: FD 00 00 00 00 00 00 38 0F 00 00 00 00 00 00 FF"), std::string::npos)
        << result.text;
}

// The screen text drops the trailing blanks of each row and keeps every row (row numbers stay)
TEST_F(McpTools_Test, InspectState_ScreenOcr_TrimsTrailingBlanks)
{
    Json::Value body;
    body["text"] = "A" + std::string(31, ' ') + "\n" + std::string(32, ' ') + "\n" + "  B" + std::string(29, ' ') + "\n";
    body["rows"] = 3;
    _caller->routes["GET /api/v1/emulator/emu-1/capture/ocr"] = {200, body};

    Json::Value args;
    args["aspects"].append("screen_ocr");
    mcp::ToolResult result = RunTool(*_registry, "inspect_state", args, *_caller);

    ASSERT_FALSE(result.isError);
    EXPECT_NE(result.text.find("[screen_ocr]\nA\n\n  B"), std::string::npos) << result.text;
    EXPECT_EQ(result.text.find("B "), std::string::npos) << result.text;
}

TEST_F(McpTools_Test, InspectState_EmitsOneProgressNotificationPerAspect)
{
    _caller->routes["GET /api/v1/emulator/emu-1"] = {200, Json::Value(Json::objectValue)};
    _caller->routes["GET /api/v1/emulator/emu-1/registers"] = {200, Json::Value(Json::objectValue)};

    struct ProgressEvent
    {
        double progress;
        double total;
        std::string message;
    };
    std::vector<ProgressEvent> events;

    Json::Value args;
    Json::Value aspects(Json::arrayValue);
    aspects.append("machine");
    aspects.append("registers");
    aspects.append("disasm");
    args["aspects"] = aspects;
    mcp::ToolResult result = RunTool(*_registry, "inspect_state", args, *_caller,
                                     [&events](double progress, double total, const std::string& message) {
                                         events.push_back({progress, total, message});
                                     });

    ASSERT_FALSE(result.isError);
    ASSERT_EQ(events.size(), 3u); // one per aspect, in request order
    EXPECT_EQ(events[0].progress, 1.0);
    EXPECT_EQ(events[0].total, 3.0);
    EXPECT_EQ(events[0].message, "machine");
    EXPECT_EQ(events[1].progress, 2.0);
    EXPECT_EQ(events[1].message, "registers");
    EXPECT_EQ(events[2].progress, 3.0);
    EXPECT_EQ(events[2].message, "disasm");
}

// ===========================================================================
// emulator_manage: features (E2)
// ===========================================================================

TEST_F(McpTools_Test, EmulatorManage_Features_ListsEveryFeatureAsText)
{
    Json::Value mouse;
    mouse["id"] = "kempstonmouse";
    mouse["alias"] = "kmouse";
    mouse["enabled"] = true;
    mouse["description"] = "Kempston Mouse on the bus";
    Json::Value sound;
    sound["id"] = "sound";
    sound["enabled"] = false;
    sound["mode"] = "hq";
    Json::Value list;
    list["features"].append(mouse);
    list["features"].append(sound);
    _caller->routes["GET /api/v1/emulator/emu-1/features"] = {200, list};

    Json::Value args;
    args["action"] = "features";
    mcp::ToolResult result = RunTool(*_registry, "emulator_manage", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("2 feature(s) of emu-1"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("- kempstonmouse (kmouse): on - Kempston Mouse on the bus"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("- sound: off, mode hq"), std::string::npos) << result.text;
    EXPECT_EQ(result.structured["features"].size(), 2u);
}

TEST_F(McpTools_Test, EmulatorManage_Feature_PutsEnabledAndSaysTheNewState)
{
    Json::Value ok;
    ok["feature_id"] = "kempstonmouse";
    ok["enabled"] = false;
    _caller->routes["PUT /api/v1/emulator/emu-1/feature/kempstonmouse"] = {200, ok};

    Json::Value args;
    args["action"] = "feature";
    args["name"] = "kempstonmouse";
    args["enabled"] = false;
    mcp::ToolResult result = RunTool(*_registry, "emulator_manage", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_EQ(result.text, "Feature kempstonmouse: off [target emu-1]");
    const FakeApiCaller::RecordedCall* call = _caller->Last("PUT", "/api/v1/emulator/emu-1/feature/kempstonmouse");
    ASSERT_NE(call, nullptr);
    ASSERT_TRUE(call->body["enabled"].isBool());
    EXPECT_FALSE(call->body["enabled"].asBool());

    // Missing arguments are refused before any feature call
    Json::Value noState;
    noState["action"] = "feature";
    noState["name"] = "kempstonmouse";
    const size_t before = _caller->calls.size();
    mcp::ToolResult refused = RunTool(*_registry, "emulator_manage", noState, *_caller);
    EXPECT_TRUE(refused.isError);
    EXPECT_NE(refused.text.find("'enabled'"), std::string::npos) << refused.text;
    for (size_t i = before; i < _caller->calls.size(); ++i)
        EXPECT_EQ(_caller->calls[i].path.find("/feature"), std::string::npos) << _caller->calls[i].path;
}

TEST_F(McpTools_Test, EmulatorManage_Feature_UnknownNameListsTheValidOnes)
{
    Json::Value unknown;
    unknown["error"] = "Not Found";
    unknown["message"] = "Unknown feature: kempstonmous";
    for (const char* id : {"sound", "kempstonmouse", "kempstonjoystick"})
        unknown["available_features"].append(id);
    _caller->routes["PUT /api/v1/emulator/emu-1/feature/kempstonmous"] = {404, unknown};

    Json::Value args;
    args["action"] = "feature";
    args["name"] = "kempstonmous";
    args["enabled"] = false;
    mcp::ToolResult result = RunTool(*_registry, "emulator_manage", args, *_caller);

    EXPECT_TRUE(result.isError);
    EXPECT_EQ(result.text, "Unknown feature 'kempstonmous'. Did you mean 'kempstonmouse'? Valid features: sound, "
                           "kempstonmouse, kempstonjoystick");

    // A feature TTD holds: the route's reason comes through
    Json::Value held;
    held["error"] = "Conflict";
    held["message"] = "turbomode is off while a TTD recording runs";
    _caller->routes["PUT /api/v1/emulator/emu-1/feature/turbomode"] = {409, held};
    args["name"] = "turbomode";
    args["enabled"] = true;
    result = RunTool(*_registry, "emulator_manage", args, *_caller);
    EXPECT_TRUE(result.isError);
    EXPECT_NE(result.text.find("turbomode is off while a TTD recording runs"), std::string::npos) << result.text;
}

TEST_F(McpTools_Test, InputTools_DescriptionsSayHowToFreeTheKempstonMousePorts)
{
    for (const char* name : {"mouse_input", "joystick_input", "emulator_manage"})
    {
        const mcp::ToolDefinition* tool = _registry->Find(name);
        ASSERT_NE(tool, nullptr) << name;
        EXPECT_NE(tool->description.find("name=kempstonmouse enabled=false"), std::string::npos) << name;
        EXPECT_NE(tool->description.find("#FADF / #FBDF / #FFDF"), std::string::npos) << name;
    }
}

// ===========================================================================
// type_input
// ===========================================================================

// keys set: the whole held-key state in one call
TEST_F(McpTools_Test, TypeInput_Set_PostsTheKeysAndSaysWhatIsHeld)
{
    Json::Value ok;
    ok["success"] = true;
    ok["keys"].append("w");
    ok["keys"].append("o");
    ok["message"] = "Keys held: w, o (every other injected key released)";
    _caller->routes["POST /api/v1/emulator/emu-1/keyboard/set"] = {200, ok};

    Json::Value args;
    args["action"] = "set";
    args["keys"].append("w");
    args["keys"].append("o");
    mcp::ToolResult result = RunTool(*_registry, "type_input", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_EQ(result.text, "Keys held: w, o (every other injected key released) [target emu-1]");
    const FakeApiCaller::RecordedCall* call = _caller->Last("POST", "/api/v1/emulator/emu-1/keyboard/set");
    ASSERT_NE(call, nullptr);
    ASSERT_EQ(call->body["keys"].size(), 2u);
    EXPECT_EQ(call->body["keys"][0].asString(), "w");

    // An empty list is a state of its own (release all), not a missing argument
    Json::Value none;
    none["action"] = "set";
    none["keys"] = Json::Value(Json::arrayValue);
    ASSERT_FALSE(RunTool(*_registry, "type_input", none, *_caller).isError);
    call = _caller->Last("POST", "/api/v1/emulator/emu-1/keyboard/set");
    ASSERT_TRUE(call->body["keys"].isArray());
    EXPECT_EQ(call->body["keys"].size(), 0u);

    // No 'keys' at all is refused
    Json::Value missing;
    missing["action"] = "set";
    EXPECT_TRUE(RunTool(*_registry, "type_input", missing, *_caller).isError);

    // The route's refusal of an unknown name comes through as the text
    Json::Value bad;
    bad["error"] = "Bad Request";
    bad["message"] = "Unknown key 'nosuchkey': a key is one name (a, enter, caps). Nothing changed";
    _caller->routes["POST /api/v1/emulator/emu-1/keyboard/set"] = {400, bad};
    result = RunTool(*_registry, "type_input", args, *_caller);
    EXPECT_TRUE(result.isError);
    EXPECT_NE(result.text.find("Unknown key 'nosuchkey'"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("Nothing changed"), std::string::npos) << result.text;
}

TEST_F(McpTools_Test, TypeInput_Type_PostsKeyboardTypeWithText)
{
    _caller->routes["POST /api/v1/emulator/emu-1/keyboard/type"] = {200, Json::Value(Json::objectValue)};

    Json::Value args;
    args["action"] = "type";
    args["text"] = "LOAD \"\"";
    RunTool(*_registry, "type_input", args, *_caller);

    EXPECT_TRUE(_caller->Saw("POST", "/api/v1/emulator/emu-1/keyboard/type"));
    EXPECT_EQ(_caller->Last("POST", "/api/v1/emulator/emu-1/keyboard/type")->body["text"].asString(), "LOAD \"\"");
}

// One call proves a fix: run_until sends keys and record with the rules
TEST_F(McpTools_Test, ControlExecution_RunUntil_SendsKeysAndRecord)
{
    Json::Value reply;
    reply["met"] = true;
    reply["text"] = "TTD recording started; keys played; met at frame 60 after 50 frames (if), PC #8000, 3 ms; paused";
    _caller->routes["POST /api/v1/emulator/emu-1/run_until"] = {200, reply};

    Json::Value args;
    args["action"] = "run_until";
    args["condition"] = "M(#816B) = 0";
    args["keys"] = "10:p*20, 40:o*30";
    args["record"] = true;
    mcp::ToolResult result = RunTool(*_registry, "control_execution", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    const auto* call = _caller->Last("POST", "/api/v1/emulator/emu-1/run_until");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["keys"].asString(), "10:p*20, 40:o*30");
    EXPECT_TRUE(call->body["record"].asBool());
    EXPECT_EQ(result.text, reply["text"].asString());
}

// release_all names a queued schedule it dropped (it would press its keys in the next run)
TEST_F(McpTools_Test, TypeInput_ReleaseAllNamesADroppedSchedule)
{
    Json::Value reply;
    reply["success"] = true;
    reply["sequence_dropped"] = true;
    _caller->routes["POST /api/v1/emulator/emu-1/keyboard/release_all"] = {200, reply};
    Json::Value args;
    args["action"] = "release_all";
    mcp::ToolResult result = RunTool(*_registry, "type_input", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("the queued key schedule was dropped too"), std::string::npos) << result.text;

    reply["sequence_dropped"] = false;
    _caller->routes["POST /api/v1/emulator/emu-1/keyboard/release_all"] = {200, reply};
    result = RunTool(*_registry, "type_input", args, *_caller);
    EXPECT_EQ(result.text.find("dropped"), std::string::npos) << result.text;
}

// R4: a key schedule goes to the route as given (a list or one text); without keys it says what to write
TEST_F(McpTools_Test, TypeInput_ScheduleForwardsKeys)
{
    _caller->routes["POST /api/v1/emulator/emu-1/keyboard/schedule"] = {200, Json::Value(Json::objectValue)};

    Json::Value args;
    args["action"] = "schedule";
    args["keys"].append("10:p*20");
    args["keys"].append("40:o*30");
    mcp::ToolResult result = RunTool(*_registry, "type_input", args, *_caller);
    EXPECT_FALSE(result.isError) << result.text;
    const auto* call = _caller->Last("POST", "/api/v1/emulator/emu-1/keyboard/schedule");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["keys"], args["keys"]);
    EXPECT_NE(result.text.find("the next run_frames / run_until / resume plays it"), std::string::npos) << result.text;

    args.removeMember("keys");
    result = RunTool(*_registry, "type_input", args, *_caller);
    EXPECT_TRUE(result.isError);
    EXPECT_NE(result.text.find("10:p*20"), std::string::npos) << result.text;
}

/// load_listing names the program's labels in its text: agents grepped the .lst for them (agent efficiency R5)
TEST_F(McpTools_Test, LoadListing_TextNamesTheLabels)
{
    Json::Value answer;
    answer["status"] = "success";
    answer["lines"] = 285;
    answer["code_lines"] = 150;
    answer["total_bytes"] = 467;
    answer["min_address"] = 0x8000;
    answer["max_address"] = 0x81D2;
    answer["main_file"] = "game.asm";
    const auto label = [&](const char* name, unsigned value, const char* kind) {
        Json::Value item;
        item["name"] = name;
        item["value"] = value;
        item["kind"] = kind;
        answer["labels"].append(item);
    };
    label("start", 0x8000, "code");
    label("paddle_x", 0x81D1, "data");
    label("ATTR", 0x5800, "const");
    _caller->routes["POST /api/v1/emulator/emu-1/listing/load"] = {200, answer};

    Json::Value args;
    args["action"] = "load_listing";
    args["path"] = "/abs/game.lst";
    mcp::ToolResult result = RunTool(*_registry, "manage_symbols", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    for (const char* part : {"game.asm", "code 0x8000-0x81D2", "3 labels", "code: start 0x8000", "data: paddle_x 0x81D1",
                             "const: ATTR 0x5800"})
        EXPECT_NE(result.text.find(part), std::string::npos) << part << " in: " << result.text;
}

/// source_at shows the line and its context in the text (the answers are text only since R3)
TEST_F(McpTools_Test, SourceAt_TextShowsTheLines)
{
    const auto line = [](int number, unsigned address, const char* source) {
        Json::Value item;
        item["line"] = number;
        item["file"] = "game.asm";
        item["has_code"] = true;
        item["address"] = address;
        item["source"] = source;
        return item;
    };
    Json::Value answer;
    answer["address"] = 0x8095;
    answer["line"] = line(103, 0x8095, "cp b");
    answer["context"].append(line(102, 0x8092, "ld a,(paddle_x)"));
    answer["context"].append(line(103, 0x8095, "cp b"));
    _caller->routes["GET /api/v1/emulator/emu-1/listing/source_at?address=0x8095"] = {200, answer};

    Json::Value args;
    args["action"] = "source_at";
    args["address"] = "0x8095";
    mcp::ToolResult result = RunTool(*_registry, "manage_symbols", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    for (const char* part : {"of 0x8095: game.asm:103 0x8095  cp b", "\n  game.asm:102 0x8092  ld a,(paddle_x)",
                             "\n> game.asm:103"})
        EXPECT_NE(result.text.find(part), std::string::npos) << part << " in: " << result.text;
}

/// With an SLD the line names its page, column and macro, a stale line says so, the load and status count the bytes
TEST_F(McpTools_Test, SourceAt_SldFieldsAndStaleInTheText)
{
    Json::Value line;
    line["line"] = 9;
    line["file"] = "main.asm";
    line["has_code"] = true;
    line["address"] = 0x8004;
    line["page"] = 2;
    line["column"] = 5;
    line["source"] = "border 2";
    line["macro_file"] = "inc.asm";
    line["macro_line"] = 4;
    line["check"] = "differs";
    line["stale"] = true;
    Json::Value answer;
    answer["address"] = 0x8004;
    answer["line"] = line;
    answer["context"].append(line);
    _caller->routes["GET /api/v1/emulator/emu-1/listing/source_at?address=0x8004"] = {200, answer};

    Json::Value args;
    args["action"] = "source_at";
    args["address"] = "0x8004";
    mcp::ToolResult result = RunTool(*_registry, "manage_symbols", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    for (const char* part : {"main.asm:9:5 0x8004 page 2  border 2", "(macro inc.asm:4)", "STALE", "\n> main.asm:9"})
        EXPECT_NE(result.text.find(part), std::string::npos) << part << " in: " << result.text;

    Json::Value status;
    status["loaded"] = true;
    status["files"].append("/abs/main.sld");
    status["files"].append("/abs/main.lst");
    status["lines"] = 30;
    status["min_address"] = 0x8000;
    status["max_address"] = 0xC004;
    status["check"]["matching"] = 12;
    status["check"]["differing"] = 1;
    status["check"]["unmapped"] = 0;
    status["check"]["unchecked"] = 0;
    _caller->routes["GET /api/v1/emulator/emu-1/listing/status"] = {200, status};
    args = Json::Value();
    args["action"] = "listing_status";
    result = RunTool(*_registry, "manage_symbols", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    for (const char* part : {"/abs/main.sld /abs/main.lst", "12 match", "1 differ (stale"})
        EXPECT_NE(result.text.find(part), std::string::npos) << part << " in: " << result.text;
}

// MCP-04: tap and combo forward count / gap_frames
TEST_F(McpTools_Test, TypeInput_Tap_ForwardsCountAndGap)
{
    _caller->routes["POST /api/v1/emulator/emu-1/keyboard/tap"] = {200, Json::Value(Json::objectValue)};
    _caller->routes["POST /api/v1/emulator/emu-1/keyboard/combo"] = {200, Json::Value(Json::objectValue)};

    Json::Value args;
    args["action"] = "tap";
    args["key"] = "down";
    args["count"] = 4;
    args["gap_frames"] = 6;
    RunTool(*_registry, "type_input", args, *_caller);
    const auto* tap = _caller->Last("POST", "/api/v1/emulator/emu-1/keyboard/tap");
    ASSERT_NE(tap, nullptr);
    EXPECT_EQ(tap->body["count"].asUInt(), 4u);
    EXPECT_EQ(tap->body["gap_frames"].asUInt(), 6u);

    args["action"] = "combo";
    args.removeMember("key");
    args["keys"].append("caps");
    args["keys"].append("6");
    RunTool(*_registry, "type_input", args, *_caller);
    const auto* combo = _caller->Last("POST", "/api/v1/emulator/emu-1/keyboard/combo");
    ASSERT_NE(combo, nullptr);
    EXPECT_EQ(combo->body["count"].asUInt(), 4u);
    EXPECT_EQ(combo->body["gap_frames"].asUInt(), 6u);
}

// ===========================================================================
// mouse_input
// ===========================================================================

TEST_F(McpTools_Test, MouseInput_Move_PostsDxDy)
{
    _caller->routes["POST /api/v1/emulator/emu-1/mouse/move"] = {200, Json::Value(Json::objectValue)};

    Json::Value args;
    args["action"] = "move";
    args["dx"] = 10;
    args["dy"] = -5;
    mcp::ToolResult result = RunTool(*_registry, "mouse_input", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    const FakeApiCaller::RecordedCall* call = _caller->Last("POST", "/api/v1/emulator/emu-1/mouse/move");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["dx"].asInt(), 10);
    EXPECT_EQ(call->body["dy"].asInt(), -5);
}

TEST_F(McpTools_Test, MouseInput_ClickWithPreMove_MovesThenClicks)
{
    _caller->routes["POST /api/v1/emulator/emu-1/mouse/move"] = {200, Json::Value(Json::objectValue)};
    _caller->routes["POST /api/v1/emulator/emu-1/mouse/click"] = {200, Json::Value(Json::objectValue)};

    Json::Value args;
    args["action"] = "click";
    args["button"] = "left";
    args["frames"] = 3;
    args["dx"] = 32;
    args["dy"] = 16;
    mcp::ToolResult result = RunTool(*_registry, "mouse_input", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    std::vector<const FakeApiCaller::RecordedCall*> posts;
    for (const auto& call : _caller->calls)
    {
        if (call.method == "POST")
        {
            posts.push_back(&call);
        }
    }
    ASSERT_EQ(posts.size(), 2u);
    EXPECT_EQ(posts[0]->path, "/api/v1/emulator/emu-1/mouse/move");
    EXPECT_EQ(posts[0]->body["dx"].asInt(), 32);
    EXPECT_EQ(posts[0]->body["dy"].asInt(), 16);
    EXPECT_EQ(posts[1]->path, "/api/v1/emulator/emu-1/mouse/click");
    EXPECT_EQ(posts[1]->body["button"].asString(), "left");
    EXPECT_EQ(posts[1]->body["frames"].asInt(), 3);
}

TEST_F(McpTools_Test, MouseInput_ClickWithPreMove_StopsOnMoveError)
{
    Json::Value error;
    error["error"] = "Bad Request";
    error["message"] = "dx must be in -127..127";
    _caller->routes["POST /api/v1/emulator/emu-1/mouse/move"] = {400, error};
    _caller->routes["POST /api/v1/emulator/emu-1/mouse/click"] = {200, Json::Value(Json::objectValue)};

    Json::Value args;
    args["action"] = "click";
    args["button"] = "left";
    args["dx"] = 100;
    mcp::ToolResult result = RunTool(*_registry, "mouse_input", args, *_caller);

    EXPECT_TRUE(result.isError);
    EXPECT_TRUE(_caller->Saw("POST", "/api/v1/emulator/emu-1/mouse/move"));
    EXPECT_FALSE(_caller->Saw("POST", "/api/v1/emulator/emu-1/mouse/click"));
}

// A pre-move beyond -127..127 glides (design 2026-10-03 §4): the click queues behind the glide in the core
TEST_F(McpTools_Test, MouseInput_ClickWithLongPreMove_Glides)
{
    _caller->routes["POST /api/v1/emulator/emu-1/mouse/glide"] = {200, Json::Value(Json::objectValue)};
    _caller->routes["POST /api/v1/emulator/emu-1/mouse/click"] = {200, Json::Value(Json::objectValue)};

    Json::Value args;
    args["action"] = "click";
    args["button"] = "left";
    args["dx"] = 300;
    args["dy"] = -40;
    mcp::ToolResult result = RunTool(*_registry, "mouse_input", args, *_caller);

    EXPECT_FALSE(result.isError) << result.text;
    EXPECT_TRUE(_caller->Saw("POST", "/api/v1/emulator/emu-1/mouse/glide"));
    EXPECT_FALSE(_caller->Saw("POST", "/api/v1/emulator/emu-1/mouse/move"));
    EXPECT_TRUE(_caller->Saw("POST", "/api/v1/emulator/emu-1/mouse/click"));
}

TEST_F(McpTools_Test, MouseInput_GlideAndStatusDevice)
{
    _caller->routes["POST /api/v1/emulator/emu-1/mouse/glide"] = {200, Json::Value(Json::objectValue)};
    _caller->routes["GET /api/v1/emulator/emu-1/mouse/status?device=sprinter"] = {200, Json::Value(Json::objectValue)};

    Json::Value args;
    args["action"] = "glide";
    args["dx"] = -1000;
    args["dy"] = 1000;
    EXPECT_FALSE(RunTool(*_registry, "mouse_input", args, *_caller).isError);
    EXPECT_TRUE(_caller->Saw("POST", "/api/v1/emulator/emu-1/mouse/glide"));

    Json::Value status;
    status["action"] = "status";
    status["device"] = "sprinter";
    EXPECT_FALSE(RunTool(*_registry, "mouse_input", status, *_caller).isError);
    EXPECT_TRUE(_caller->Saw("GET", "/api/v1/emulator/emu-1/mouse/status?device=sprinter"));
}

TEST_F(McpTools_Test, MouseInput_Press_RequiresButton)
{
    Json::Value args;
    args["action"] = "press";
    mcp::ToolResult result = RunTool(*_registry, "mouse_input", args, *_caller);

    EXPECT_TRUE(result.isError);
    EXPECT_EQ(result.text, "press requires 'button'");
    EXPECT_TRUE(_caller->calls.empty());
}

TEST_F(McpTools_Test, MouseInput_Status_GetsStatus)
{
    _caller->routes["GET /api/v1/emulator/emu-1/mouse/status"] = {200, Json::Value(Json::objectValue)};

    Json::Value args;
    args["action"] = "status";
    mcp::ToolResult result = RunTool(*_registry, "mouse_input", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_TRUE(_caller->Saw("GET", "/api/v1/emulator/emu-1/mouse/status"));
}

// ===========================================================================
// Phase-2 smart tools — endpoint spot checks
// ===========================================================================

TEST_F(McpTools_Test, DebugCode_Assemble_PostsCodeAndAddress)
{
    Json::Value response;
    response["bytes_assembled"] = 4;
    response["start_address"] = "0x8000";
    _caller->routes["POST /api/v1/emulator/emu-1/assemble"] = {200, response};

    Json::Value args;
    args["action"] = "assemble";
    args["code"] = "nop\nld a,1";
    args["address"] = "0x8000";
    mcp::ToolResult result = RunTool(*_registry, "debug_code", args, *_caller);

    ASSERT_FALSE(result.isError);
    const FakeApiCaller::RecordedCall* call = _caller->Last("POST", "/api/v1/emulator/emu-1/assemble");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["code"].asString(), "nop\nld a,1");
    EXPECT_EQ(call->body["address"].asString(), "0x8000");
    EXPECT_TRUE(call->body["write"].asBool());
}

TEST_F(McpTools_Test, AnalyzePerformance_FrameCost_GetsEndpoint)
{
    _caller->routes["GET /api/v1/emulator/emu-1/frame_cost"] = {200, Json::Value(Json::objectValue)};

    Json::Value args;
    args["action"] = "frame_cost";
    RunTool(*_registry, "analyze_performance", args, *_caller);

    EXPECT_TRUE(_caller->Saw("GET", "/api/v1/emulator/emu-1/frame_cost"));
}

TEST_F(McpTools_Test, AnalyzePerformance_Vdac2LineBudget_GetsMetricsAndSummarizes)
{
    Json::Value reply;
    reply["valid"] = true;
    reply["frame"] = 1234;
    reply["lines"] = 768;
    reply["hard_budget"] = 1344;
    reply["soft_budget"] = 1209;
    reply["worst_line"] = 402;
    reply["worst_clocks"] = 1247;
    reply["lines_over_soft"] = 12;
    reply["lines_over_hard"] = 0;
    reply["margin"] = 10;
    reply["measure_always"] = false;
    reply["in_flight"]["known"] = false;
    reply["in_flight"]["reason"] = "the machine is running: pause it to read the frame in flight";
    _caller->routes["GET /api/v1/emulator/emu-1/vdac2/metrics?lines=1&in_flight=1"] = {200, reply};

    Json::Value args;
    args["action"] = "vdac2_line_budget";
    args["lines"] = true;
    args["in_flight"] = true;
    mcp::ToolResult result = RunTool(*_registry, "analyze_performance", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("worst line 402 = 1247 of 1344"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("12 line(s) over soft"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("pause it"), std::string::npos) << result.text;
}

TEST_F(McpTools_Test, AnalyzePerformance_Vdac2LineBudgetSet_PutsAndValidates)
{
    Json::Value reply;
    reply["valid"] = false;
    reply["measure_always"] = true;
    _caller->routes["PUT /api/v1/emulator/emu-1/vdac2/metrics"] = {200, reply};

    Json::Value args;
    args["action"] = "vdac2_line_budget_set";
    args["measure_always"] = true;
    mcp::ToolResult result = RunTool(*_registry, "analyze_performance", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    const FakeApiCaller::RecordedCall* call = _caller->Last("PUT", "/api/v1/emulator/emu-1/vdac2/metrics");
    ASSERT_NE(call, nullptr);
    EXPECT_TRUE(call->body["measure_always"].asBool());
    EXPECT_FALSE(call->body.isMember("margin"));
    EXPECT_NE(result.text.find("not measured"), std::string::npos) << result.text;

    Json::Value bad;
    bad["action"] = "vdac2_line_budget_set";
    bad["margin"] = 60;
    EXPECT_TRUE(RunTool(*_registry, "analyze_performance", bad, *_caller).isError);
    Json::Value empty;
    empty["action"] = "vdac2_line_budget_set";
    EXPECT_TRUE(RunTool(*_registry, "analyze_performance", empty, *_caller).isError);
}

TEST_F(McpTools_Test, Vdac4State_GetsStateAndSummarizes)
{
    Json::Value reply;
    reply["tang"]["personality"] = "ft";
    reply["tang"]["armed"] = true;
    reply["tang"]["esp_host"] = true;
    reply["tang"]["ram_g_3mb"] = false;
    reply["esp"]["phase"] = "running";
    reply["esp"]["ms"] = 12345;
    reply["esp"]["boots"] = 1;
    reply["esp"]["last_error"] = "";
    reply["app"]["running"] = true;
    reply["app"]["module"] = "doom.zm";
    reply["app"]["name"] = "DOOM";
    reply["app"]["version"] = "1.2";
    reply["app"]["error"] = "";
    reply["packets"]["count"] = 77;
    reply["audio"]["input_rate"] = 11025;
    reply["audio"]["output_rate"] = 48000;
    reply["audio"]["underruns"] = 3;
    reply["threads"]["esp_thread"] = true;
    reply["threads"]["ft_draw_thread"] = true;
    reply["threads"]["ft_draw_threads"] = 4;
    reply["threads"]["esp_latency_ms"] = 4;
    reply["threads"]["esp_jobs"] = 2000;
    for (int i = 0; i < 12; ++i)
        reply["log"].append("line " + std::to_string(i));
    _caller->routes["GET /api/v1/emulator/emu-1/vdac4/state?log=12"] = {200, reply};

    Json::Value args;
    args["log"] = 12;
    mcp::ToolResult result = RunTool(*_registry, "vdac4_state", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_TRUE(_caller->Saw("GET", "/api/v1/emulator/emu-1/vdac4/state?log=12"));
    EXPECT_NE(result.text.find("Tang personality ft, armed, ESP host"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("ESP: running, 12345 ms"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("running \"DOOM\" 1.2 (doom.zm)"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("11025 Hz -> 48000 Hz"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("underruns 3"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("ESP jobs on a worker, FT work inline, FT drawing on its renderer thread in 4 line threads, latency 4 ms; 2000 jobs"), std::string::npos)
        << result.text;
    // the text keeps the last 10 lines, structuredContent all 12
    EXPECT_NE(result.text.find("Log (last 10 of 12)"), std::string::npos) << result.text;
    EXPECT_EQ(result.text.find("line 1\n"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("line 11"), std::string::npos) << result.text;
    EXPECT_EQ(result.structured["log"].size(), 12u);
}

TEST_F(McpTools_Test, Vdac4State_NoBoardAndBadLogAreErrors)
{
    Json::Value refusal;
    refusal["error"] = "No VDAC4 Board";
    refusal["message"] = "not a TS-Conf machine";
    _caller->routes["GET /api/v1/emulator/emu-1/vdac4/state?log=50"] = {409, refusal};

    mcp::ToolResult result = RunTool(*_registry, "vdac4_state", Json::Value(Json::objectValue), *_caller);
    ASSERT_TRUE(result.isError);
    EXPECT_NE(result.text.find("No VDAC4 Board: not a TS-Conf machine"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("TSL-VDAC4"), std::string::npos) << result.text;

    Json::Value bad;
    bad["log"] = -1;
    EXPECT_TRUE(RunTool(*_registry, "vdac4_state", bad, *_caller).isError);
}

TEST_F(McpTools_Test, Vdac4EspMemory_DumpsTheAppBytes)
{
    Json::Value reply;
    reply["address"] = 0x1234;
    reply["size"] = 18;
    reply["app"] = true;
    reply["hex"] = "000102030405060708090a0b0c0d0e0f6411";
    _caller->routes["GET /api/v1/emulator/emu-1/vdac4/esp/memory?address=0x1234&size=18&app=1"] = {200, reply};

    Json::Value args;
    args["address"] = "0x1234";
    args["size"] = 18;
    args["app"] = true;
    mcp::ToolResult result = RunTool(*_registry, "vdac4_esp_memory", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("18 bytes at 0x1234 of the app's ELF image"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("00001234: 00 01 02"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("00001244: 64 11"), std::string::npos) << "the second line: " << result.text;
    EXPECT_EQ(result.structured["hex"].asString(), reply["hex"].asString());

    Json::Value missing(Json::objectValue);
    EXPECT_TRUE(RunTool(*_registry, "vdac4_esp_memory", missing, *_caller).isError) << "the address is required";
    Json::Value big;
    big["address"] = "0";
    big["size"] = 5000;
    EXPECT_TRUE(RunTool(*_registry, "vdac4_esp_memory", big, *_caller).isError);
}

TEST_F(McpTools_Test, AnalyzePerformance_MemoryCounters_ListsCellsInText)
{
    Json::Value reply;
    reply["space"] = "phys";
    reply["session_state"] = "capturing";
    reply["allocated"] = true;
    reply["totals"]["reads"] = 7;
    reply["totals"]["writes"] = 0;
    reply["totals"]["executes"] = 40;
    reply["matched"] = 2;
    reply["min"] = 1;
    reply["kinds"] = "x";
    Json::Value cell(Json::arrayValue);
    cell.append(0x15C08);
    cell.append(7);
    cell.append(0);
    cell.append(40);
    cell.append("ram5");
    reply["cells"].append(cell);
    _caller->routes["GET /api/v1/emulator/emu-1/profiler/memory/counters?space=phys&format=top&kinds=x&limit=4"] = {200,
                                                                                                                   reply};

    Json::Value args;
    args["action"] = "memory_counters";
    args["space"] = "phys";
    args["kinds"] = "x";
    args["limit"] = 4;
    mcp::ToolResult result = RunTool(*_registry, "analyze_performance", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("1 cell(s) of 2 at or above min 1 (x)"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("0x15C08 (ram5 0x1C08) r=7 w=0 x=40"), std::string::npos) << result.text;

    args["view"] = "heaviest";
    EXPECT_TRUE(RunTool(*_registry, "analyze_performance", args, *_caller).isError);
}

TEST_F(McpTools_Test, AnalyzePerformance_MemoryWatch_AddsPortAndRefusesWithoutName)
{
    _caller->routes["POST /api/v1/emulator/emu-1/profiler/memory/watches"] = {200, Json::Value(Json::objectValue)};

    Json::Value args;
    args["action"] = "memory_watch";
    args["op"] = "add";
    args["name"] = "kempston";
    args["port"] = "0x1F";
    args["mask"] = 255;
    args["values"] = true;
    mcp::ToolResult result = RunTool(*_registry, "analyze_performance", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    const FakeApiCaller::RecordedCall* call = _caller->Last("POST", "/api/v1/emulator/emu-1/profiler/memory/watches");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["name"].asString(), "kempston");
    EXPECT_EQ(call->body["port"].asString(), "0x1F");
    EXPECT_EQ(call->body["mask"].asString(), "255");
    EXPECT_TRUE(call->body["values"].asBool());

    Json::Value nameless;
    nameless["action"] = "memory_watch";
    nameless["op"] = "remove";
    EXPECT_TRUE(RunTool(*_registry, "analyze_performance", nameless, *_caller).isError);
}

TEST_F(McpTools_Test, ManageSymbols_List_GetsLabels)
{
    _caller->routes["GET /api/v1/emulator/emu-1/labels"] = {200, Json::Value(Json::objectValue)};

    Json::Value args;
    args["action"] = "list";
    RunTool(*_registry, "manage_symbols", args, *_caller);

    EXPECT_TRUE(_caller->Saw("GET", "/api/v1/emulator/emu-1/labels"));
}

// An agent may see only the text: sets and formats list their rows there
TEST_F(McpTools_Test, ManageSymbols_SetsAndFormatsAreListedInTheText)
{
    Json::Value sets(Json::objectValue);
    sets["cpu"] = "gs";
    sets["labels"] = 412;
    Json::Value set(Json::objectValue);
    set["id"] = "bundle:gs:neogs";
    set["title"] = "NeoGS firmware v1.11";
    set["symbols"] = 412;
    set["priority"] = 50;
    set["enabled"] = true;
    set["origin"]["kind"] = "bundle";
    set["origin"]["where"] = "neogs.map";
    sets["sets"].append(set);
    set["id"] = "user";
    set["title"] = "";
    set["symbols"] = 2;
    set["priority"] = 100;
    set["enabled"] = false;
    set["origin"] = Json::Value(Json::objectValue);
    sets["sets"].append(set);
    _caller->routes["GET /api/v1/emulator/emu-1/symbols/sets?cpu=gs"] = {200, sets};

    Json::Value args;
    args["action"] = "sets";
    args["cpu"] = "gs";
    mcp::ToolResult result = RunTool(*_registry, "manage_symbols", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("of cpu gs: 2, 412 labels"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("bundle:gs:neogs · NeoGS firmware v1.11 · 412 symbols · priority 50"), std::string::npos)
        << result.text;
    EXPECT_NE(result.text.find("2 symbols · priority 100 · disabled"), std::string::npos) << result.text;

    Json::Value formats(Json::objectValue);
    Json::Value format(Json::objectValue);
    format["id"] = "sjasmplus-sld";
    format["title"] = "sjasmplus SLD";
    format["extensions"].append(".sld");
    format["pages"] = true;
    formats["formats"].append(format);
    _caller->routes["GET /api/v1/emulator/emu-1/symbols/formats"] = {200, formats};
    args = Json::Value(Json::objectValue);
    args["action"] = "formats";
    result = RunTool(*_registry, "manage_symbols", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("sjasmplus-sld · sjasmplus SLD · .sld · pages"), std::string::npos) << result.text;
}

TEST_F(McpTools_Test, ManageSymbols_SetsImportExport_MapToTheSymbolRoutes)
{
    for (const char* route : {"GET /api/v1/emulator/emu-1/symbols/sets", "GET /api/v1/emulator/emu-1/symbols/formats",
                              "PUT /api/v1/emulator/emu-1/symbols/sets", "POST /api/v1/emulator/emu-1/symbols/import",
                              "POST /api/v1/emulator/emu-1/symbols/export", "DELETE /api/v1/emulator/emu-1/symbols/sets?id=file%3A%2Fx%2Fa.sym"})
        _caller->routes[route] = {200, Json::Value(Json::objectValue)};

    Json::Value args;
    args["action"] = "sets";
    RunTool(*_registry, "manage_symbols", args, *_caller);
    EXPECT_TRUE(_caller->Saw("GET", "/api/v1/emulator/emu-1/symbols/sets"));

    Json::Value import;
    import["action"] = "import";
    import["path"] = "/x/a.sym";
    import["set"] = "game";
    import["policy"] = "replace";
    RunTool(*_registry, "manage_symbols", import, *_caller);
    const auto* call = _caller->Last("POST", "/api/v1/emulator/emu-1/symbols/import");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["set"].asString(), "game");
    EXPECT_EQ(call->body["policy"].asString(), "replace");

    Json::Value change;
    change["action"] = "set_enable";
    change["id"] = "file:/x/a.sym";
    change["enabled"] = false;
    RunTool(*_registry, "manage_symbols", change, *_caller);
    call = _caller->Last("PUT", "/api/v1/emulator/emu-1/symbols/sets");
    ASSERT_NE(call, nullptr);
    EXPECT_FALSE(call->body["enabled"].asBool());

    Json::Value drop;
    drop["action"] = "drop";
    drop["id"] = "file:/x/a.sym";
    RunTool(*_registry, "manage_symbols", drop, *_caller);
    EXPECT_TRUE(_caller->Saw("DELETE", "/api/v1/emulator/emu-1/symbols/sets?id=file%3A%2Fx%2Fa.sym"));

    _caller->routes["POST /api/v1/emulator/emu-1/symbols/import/source"] = {200, Json::Value(Json::objectValue)};
    Json::Value fromSource;
    fromSource["action"] = "import_source";
    fromSource["path"] = "disk:A/GAME.H";
    fromSource["main"] = "GAME";
    RunTool(*_registry, "manage_symbols", fromSource, *_caller);
    call = _caller->Last("POST", "/api/v1/emulator/emu-1/symbols/import/source");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["main"].asString(), "GAME");

    Json::Value missing;
    missing["action"] = "export";
    EXPECT_TRUE(RunTool(*_registry, "manage_symbols", missing, *_caller).isError);
}

/// manage_symbols cpu: a sound card CPU's labels and sets go as ?cpu= / body cpu; the main CPU's listing actions refuse it
TEST_F(McpTools_Test, ManageSymbols_Cpu_NamesTheCardsLabels)
{
    for (const char* route : {"GET /api/v1/emulator/emu-1/labels?cpu=gs", "GET /api/v1/emulator/emu-1/labels/resolve?name=COMINT&cpu=gs",
                              "GET /api/v1/emulator/emu-1/symbols/sets?cpu=gs", "POST /api/v1/emulator/emu-1/symbols/import"})
        _caller->routes[route] = {200, Json::Value(Json::objectValue)};

    Json::Value args;
    args["action"] = "list";
    args["cpu"] = "gs";
    RunTool(*_registry, "manage_symbols", args, *_caller);
    EXPECT_TRUE(_caller->Saw("GET", "/api/v1/emulator/emu-1/labels?cpu=gs"));

    args["action"] = "resolve";
    args["name"] = "COMINT";
    RunTool(*_registry, "manage_symbols", args, *_caller);
    EXPECT_TRUE(_caller->Saw("GET", "/api/v1/emulator/emu-1/labels/resolve?name=COMINT&cpu=gs"));

    Json::Value sets;
    sets["action"] = "sets";
    sets["cpu"] = "gs";
    RunTool(*_registry, "manage_symbols", sets, *_caller);
    EXPECT_TRUE(_caller->Saw("GET", "/api/v1/emulator/emu-1/symbols/sets?cpu=gs"));

    Json::Value import;
    import["action"] = "import";
    import["path"] = "/x/gs.map";
    import["cpu"] = "gs";
    RunTool(*_registry, "manage_symbols", import, *_caller);
    const auto* call = _caller->Last("POST", "/api/v1/emulator/emu-1/symbols/import");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["cpu"].asString(), "gs");

    Json::Value listing;
    listing["action"] = "source_at";
    listing["address"] = "0x026B";
    listing["cpu"] = "gs";
    EXPECT_TRUE(RunTool(*_registry, "manage_symbols", listing, *_caller).isError);
}

TEST_F(McpTools_Test, AsmSource_ActionsMapToTheAsmRoutes)
{
    for (const char* route : {"GET /api/v1/asm/formats", "GET /api/v1/emulator/emu-1/asm/files?drive=B", "POST /api/v1/emulator/emu-1/asm/convert"})
        _caller->routes[route] = {200, Json::Value(Json::objectValue)};

    Json::Value formats;
    formats["action"] = "formats";
    RunTool(*_registry, "asm_source", formats, *_caller);
    EXPECT_TRUE(_caller->Saw("GET", "/api/v1/asm/formats"));

    Json::Value files;
    files["action"] = "files";
    files["drive"] = "B";
    RunTool(*_registry, "asm_source", files, *_caller);
    EXPECT_TRUE(_caller->Saw("GET", "/api/v1/emulator/emu-1/asm/files?drive=B"));

    Json::Value convert;
    convert["action"] = "convert";
    convert["path"] = "disk:A/GAME.H";
    convert["to"] = "sjasmplus";
    convert["z80n"] = true;
    RunTool(*_registry, "asm_source", convert, *_caller);
    const auto* call = _caller->Last("POST", "/api/v1/emulator/emu-1/asm/convert");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["path"].asString(), "disk:A/GAME.H");
    EXPECT_EQ(call->body["to"].asString(), "sjasmplus");
    EXPECT_EQ(call->body["z80n"].asString(), "true");

    Json::Value bad;
    bad["action"] = "assemble";
    EXPECT_TRUE(RunTool(*_registry, "asm_source", bad, *_caller).isError);
}

TEST_F(McpTools_Test, AsmSource_SyncActionsMapToTheSyncRoutes)
{
    for (const char* route : {"GET /api/v1/emulator/emu-1/asm/sync?assembler=tasm-4.12", "POST /api/v1/emulator/emu-1/asm/sync/probe",
                              "POST /api/v1/emulator/emu-1/asm/sync/extract"})
        _caller->routes[route] = {200, Json::Value(Json::objectValue)};

    Json::Value status;
    status["action"] = "sync_status";
    status["assembler"] = "tasm-4.12";
    RunTool(*_registry, "asm_source", status, *_caller);
    EXPECT_TRUE(_caller->Saw("GET", "/api/v1/emulator/emu-1/asm/sync?assembler=tasm-4.12"));

    Json::Value probe;
    probe["action"] = "sync_probe";
    RunTool(*_registry, "asm_source", probe, *_caller);
    EXPECT_TRUE(_caller->Saw("POST", "/api/v1/emulator/emu-1/asm/sync/probe"));

    Json::Value extract;
    extract["action"] = "sync_extract";
    extract["as"] = "dialect";
    extract["to"] = "sjasmplus";
    RunTool(*_registry, "asm_source", extract, *_caller);
    const auto* call = _caller->Last("POST", "/api/v1/emulator/emu-1/asm/sync/extract");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["as"].asString(), "dialect");
    EXPECT_EQ(call->body["to"].asString(), "sjasmplus");

    for (const char* route : {"POST /api/v1/emulator/emu-1/asm/sync/watch", "DELETE /api/v1/emulator/emu-1/asm/sync/watch",
                              "GET /api/v1/emulator/emu-1/asm/sync/hints"})
        _caller->routes[route] = {200, Json::Value(Json::objectValue)};
    Json::Value watch;
    watch["action"] = "sync_watch";
    watch["interval"] = 100;
    RunTool(*_registry, "asm_source", watch, *_caller);
    call = _caller->Last("POST", "/api/v1/emulator/emu-1/asm/sync/watch");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["interval"].asString(), "100");
    Json::Value hints;
    hints["action"] = "sync_hints";
    RunTool(*_registry, "asm_source", hints, *_caller);
    EXPECT_TRUE(_caller->Saw("GET", "/api/v1/emulator/emu-1/asm/sync/hints"));
    Json::Value unwatch;
    unwatch["action"] = "sync_unwatch";
    RunTool(*_registry, "asm_source", unwatch, *_caller);
    EXPECT_TRUE(_caller->Saw("DELETE", "/api/v1/emulator/emu-1/asm/sync/watch"));
}

TEST_F(McpTools_Test, CaptureMedia_ScreenDigest_GetsDigestEndpoint)
{
    Json::Value response;
    response["combined"] = "0x1234567890ABCDEF";
    _caller->routes["GET /api/v1/emulator/emu-1/state/screen/digest"] = {200, response};

    Json::Value args;
    args["action"] = "screen_digest";
    mcp::ToolResult result = RunTool(*_registry, "capture_media", args, *_caller);

    ASSERT_FALSE(result.isError);
    EXPECT_TRUE(_caller->Saw("GET", "/api/v1/emulator/emu-1/state/screen/digest"));
}

namespace
{
/// What GET /capture/screen answers for a whole Pentagon frame
Json::Value ScreenshotBody(bool saved = false)
{
    Json::Value body;
    body["status"] = "success";
    body["format"] = "png";
    body["area"] = "full";
    body["width"] = 352;
    body["height"] = 288;
    body["size"] = 1234;
    body["frame"]["width"] = 352;
    body["frame"]["height"] = 288;
    body["frame"]["mode"] = "Pentagon128K";
    body["frame"]["source"] = "native";
    body["frame"]["frame_number"] = 77;
    body["screen_window"]["x"] = 48;
    body["screen_window"]["y"] = 48;
    body["screen_window"]["width"] = 256;
    body["screen_window"]["height"] = 192;
    body["crop"]["x"] = 0;
    body["crop"]["y"] = 0;
    body["crop"]["width"] = 352;
    body["crop"]["height"] = 288;
    if (saved)
    {
        body["saved"] = true;
        body["file"] = "scratch/my shot.png";
    }
    else
    {
        body["data"] = "iVBORw0KGgo=";
    }
    return body;
}
}  // namespace

TEST_F(McpTools_Test, CaptureMedia_Screenshot_WithoutArguments_LeavesTheDefaultsToTheServer)
{
    _caller->routes["GET /api/v1/emulator/emu-1/capture/screen"] = {200, ScreenshotBody()};

    Json::Value args;
    args["action"] = "screenshot";
    mcp::ToolResult result = RunTool(*_registry, "capture_media", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_TRUE(_caller->Saw("GET", "/api/v1/emulator/emu-1/capture/screen"))
        << "no query: the server's defaults (whole frame, PNG) apply";
}

TEST_F(McpTools_Test, CaptureMedia_Screenshot_ForwardsAreaFormatAndAnEncodedPath)
{
    const std::string route = "/api/v1/emulator/emu-1/capture/screen?format=png&area=screen&path=scratch%2Fmy%20shot.png";
    _caller->routes["GET " + route] = {200, ScreenshotBody(true)};

    Json::Value args;
    args["action"] = "screenshot";
    args["area"] = "screen";
    args["format"] = "png";
    args["path"] = "scratch/my shot.png";
    mcp::ToolResult result = RunTool(*_registry, "capture_media", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_TRUE(_caller->Saw("GET", route)) << "a path with a slash and a space must be percent-encoded";
    EXPECT_NE(result.text.find("saved to scratch/my shot.png"), std::string::npos) << result.text;
}

TEST_F(McpTools_Test, CaptureMedia_Screenshot_SaysWhatTheImageIs)
{
    _caller->routes["GET /api/v1/emulator/emu-1/capture/screen"] = {200, ScreenshotBody()};

    Json::Value args;
    args["action"] = "screenshot";
    mcp::ToolResult result = RunTool(*_registry, "capture_media", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("352x288 png"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("full of the 352x288 Pentagon128K frame"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("screen window 256x192 at (48,48)"), std::string::npos) << result.text;
    EXPECT_FALSE(result.structured.isMember("data")) << "the pixels only come with include_image";
    EXPECT_TRUE(result.structured.isMember("screen_window")) << "the geometry stays in the structured answer";
}

TEST_F(McpTools_Test, CaptureMedia_Screenshot_IncludeImageKeepsTheData)
{
    _caller->routes["GET /api/v1/emulator/emu-1/capture/screen"] = {200, ScreenshotBody()};

    Json::Value args;
    args["action"] = "screenshot";
    args["include_image"] = true;
    mcp::ToolResult result = RunTool(*_registry, "capture_media", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_EQ(result.structured["data"].asString(), "iVBORw0KGgo=");
}

TEST_F(McpTools_Test, CaptureMedia_Screenshot_LiveFrameIsAskedForAndTheBeamIsReported)
{
    Json::Value body = ScreenshotBody();
    body["source"] = "live";
    body["frame"]["partial"] = true;
    body["frame"]["beam"]["line"] = 120;
    body["frame"]["beam"]["tstate"] = 26880;
    _caller->routes["GET /api/v1/emulator/emu-1/capture/screen?source=live"] = {200, body};

    Json::Value args;
    args["action"] = "screenshot";
    args["source"] = "live";
    mcp::ToolResult result = RunTool(*_registry, "capture_media", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_TRUE(_caller->Saw("GET", "/api/v1/emulator/emu-1/capture/screen?source=live"));
    EXPECT_NE(result.text.find("live frame"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("beam stopped at line 120 T 26880 (half-drawn frame)"), std::string::npos) << result.text;
}

TEST_F(McpTools_Test, CaptureMedia_Screenshot_AServerRefusalIsAnErrorWithItsReason)
{
    Json::Value refusal;
    refusal["error"] = "Bad Request";
    refusal["message"] = "Unknown area 'border': use full or screen";
    _caller->routes["GET /api/v1/emulator/emu-1/capture/screen?area=border"] = {400, refusal};

    Json::Value args;
    args["action"] = "screenshot";
    args["area"] = "border";
    mcp::ToolResult result = RunTool(*_registry, "capture_media", args, *_caller);

    ASSERT_TRUE(result.isError);
    EXPECT_NE(result.text.find("Unknown area 'border'"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("400"), std::string::npos) << result.text;
}

TEST_F(McpTools_Test, CaptureMedia_BoundedEveryNthRecording_ReportsCapturedFramesProgress)
{
    // One route covers start/pause/resume/stop — FakeApiCaller routes by method+path
    _caller->routes["POST /api/v1/emulator/emu-1/video/record"] = {200, Json::Value(Json::objectValue)};
    _caller->routes["POST /api/v1/emulator/emu-1/run_frames"] = {200, Json::Value(Json::objectValue)};

    std::vector<std::pair<double, std::string>> events;

    Json::Value args;
    args["action"] = "record_start";
    args["frames"] = 3;
    args["every_nth"] = 2; // skip-cycle: capture 1, skip 1 — 3 cycles total
    mcp::ToolResult result = RunTool(*_registry, "capture_media", args, *_caller,
                                     [&events](double progress, double total, const std::string& message) {
                                         events.push_back({progress / total, message});
                                     });

    ASSERT_FALSE(result.isError) << result.text;
    ASSERT_EQ(events.size(), 3u); // one per captured frame (small count → no throttling)
    double previous = 0.0;
    for (const auto& event : events)
    {
        EXPECT_GT(event.first, previous); // monotonically increasing per MCP spec
        EXPECT_NE(event.second.find("captured"), std::string::npos);
        previous = event.first;
    }
    EXPECT_EQ(events.back().first, 1.0); // final report reaches 100%
}

TEST_F(McpTools_Test, CaptureMedia_RecordStartForwardsAudioAndStaysOpenWithoutFrames)
{
    Json::Value started;
    started["status"] = "success";
    started["format"] = "h264";
    started["output"] = "/tmp/rec.mp4";
    started["audio"] = true;
    started["audio_codec"] = "aac";
    started["audio_sample_rate"] = 44100;
    _caller->routes["POST /api/v1/emulator/emu-1/video/record"] = {200, started};

    Json::Value args;
    args["action"] = "record_start";
    args["format"] = "h264";
    args["filename"] = "/tmp/rec.mp4";
    args["scale"] = 2;
    args["audio"] = "aac";
    args["audio_bitrate"] = 192;
    args["video_bitrate"] = 8000;
    mcp::ToolResult result = RunTool(*_registry, "capture_media", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    const auto* call = _caller->Last("POST", "/api/v1/emulator/emu-1/video/record");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["action"].asString(), "start");
    EXPECT_EQ(call->body["audio"].asString(), "aac");
    EXPECT_EQ(call->body["audio_bitrate"].asUInt(), 192u);
    EXPECT_EQ(call->body["video_bitrate"].asUInt(), 8000u);
    EXPECT_EQ(call->body["scale"].asUInt(), 2u);

    // No 'frames': the session stays open for record_stop - no frames run, no stop sent
    EXPECT_FALSE(_caller->Saw("POST", "/api/v1/emulator/emu-1/run_frames"));
    size_t recordCalls = 0;
    for (const auto& c : _caller->calls)
        recordCalls += c.path == "/api/v1/emulator/emu-1/video/record" ? 1 : 0;
    EXPECT_EQ(recordCalls, 1u);
    EXPECT_NE(result.text.find("Recording started"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("aac audio 44100 Hz"), std::string::npos) << result.text;
}

TEST_F(McpTools_Test, CaptureMedia_RecordStartRefusedByServerIsAnError)
{
    Json::Value refused;
    refused["error"] = "Bad Request";
    refused["message"] = "GIF has no audio track.";
    _caller->routes["POST /api/v1/emulator/emu-1/video/record"] = {400, refused};

    Json::Value args;
    args["action"] = "record_start";
    args["format"] = "gif";
    args["audio"] = "aac";
    mcp::ToolResult result = RunTool(*_registry, "capture_media", args, *_caller);

    ASSERT_TRUE(result.isError);
    EXPECT_NE(result.text.find("GIF has no audio"), std::string::npos) << result.text;
}

namespace
{
Json::Value TemporalStatusBody(const std::string& algorithm, bool active)
{
    Json::Value status;
    status["algorithm"] = algorithm;
    status["active"] = active;
    status["inactive_reason"] = "";
    status["video_delay_frames"] = algorithm.empty() ? 2 : 7;
    status["video_delay_ms"] = algorithm.empty() ? 40.96 : 143.36;
    status["audio_extra_delay_frames"] = algorithm.empty() ? 0 : 5;
    status["processed"] = 100;
    status["written"] = 100;
    status["shown_raw"] = 3;
    status["correcting"] = active;
    status["showing_processed"] = active;
    status["corrected_frames"] = 40;
    status["late"] = 0;
    if (active)
    {
        status["shown_frame"]["pattern"] = "period 2";
        status["shown_frame"]["period2"] = 1.1;
    }
    status["restarts"] = 0;
    status["last_ms"] = 4.9;
    status["average_ms"] = 4.8;
    status["algorithms"].append("mod-tpgwafsd");
    status["default_algorithm"] = "mod-tpgwafsd";
    return status;
}
} // namespace

TEST_F(McpTools_Test, CaptureMedia_TemporalStatus_GetsTemporalRouteWithSummary)
{
    _caller->routes["GET /api/v1/emulator/emu-1/video/temporal"] = {200, TemporalStatusBody("mod-tpgwafsd", true)};

    Json::Value args;
    args["action"] = "temporal_status";
    mcp::ToolResult result = RunTool(*_registry, "capture_media", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_TRUE(_caller->Saw("GET", "/api/v1/emulator/emu-1/video/temporal"));
    EXPECT_NE(result.text.find("ZX DLSS mod-tpgwafsd active, video +7 frames (143 ms), audio +5, 4.8 ms/frame, "
                               "correcting (period 2), corrected 40 of 100, shown raw 3, late 0, restarts 0"),
              std::string::npos)
        << result.text;
    EXPECT_EQ(result.structured["default_algorithm"].asString(), "mod-tpgwafsd");
}

TEST_F(McpTools_Test, CaptureMedia_TemporalSet_PutsAlgorithm)
{
    _caller->routes["PUT /api/v1/emulator/emu-1/video/temporal"] = {200, TemporalStatusBody("mod-tpgwafsd", true)};

    Json::Value args;
    args["action"] = "temporal_set";
    args["algorithm"] = "mod-tpgwafsd";
    mcp::ToolResult result = RunTool(*_registry, "capture_media", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    const auto* call = _caller->Last("PUT", "/api/v1/emulator/emu-1/video/temporal");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["algorithm"].asString(), "mod-tpgwafsd");
    EXPECT_NE(result.text.find("ZX DLSS mod-tpgwafsd active"), std::string::npos) << result.text;
}

TEST_F(McpTools_Test, CaptureMedia_TemporalSetOff_SendsEmptyAlgorithm)
{
    _caller->routes["PUT /api/v1/emulator/emu-1/video/temporal"] = {200, TemporalStatusBody("", false)};

    Json::Value args;
    args["action"] = "temporal_set";
    args["algorithm"] = "off";
    mcp::ToolResult result = RunTool(*_registry, "capture_media", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    const auto* call = _caller->Last("PUT", "/api/v1/emulator/emu-1/video/temporal");
    ASSERT_NE(call, nullptr);
    EXPECT_TRUE(call->body.isMember("algorithm"));
    EXPECT_EQ(call->body["algorithm"].asString(), "");
    EXPECT_NE(result.text.find("ZX DLSS off, video +2 frames"), std::string::npos) << result.text;
}

TEST_F(McpTools_Test, CaptureMedia_TemporalSet_RejectsMissingAlgorithmAndReportsUnknownName)
{
    Json::Value args;
    args["action"] = "temporal_set";
    mcp::ToolResult missing = RunTool(*_registry, "capture_media", args, *_caller);
    EXPECT_TRUE(missing.isError);
    EXPECT_FALSE(_caller->Saw("PUT", "/api/v1/emulator/emu-1/video/temporal"));

    Json::Value error;
    error["error"] = "Bad Request";
    error["message"] = "Unknown temporal algorithm 'nope'. Valid: mod-tpgwafsd, off";
    _caller->routes["PUT /api/v1/emulator/emu-1/video/temporal"] = {400, error};
    args["algorithm"] = "nope";
    mcp::ToolResult unknown = RunTool(*_registry, "capture_media", args, *_caller);
    EXPECT_TRUE(unknown.isError);
    EXPECT_NE(unknown.text.find("HTTP 400"), std::string::npos) << unknown.text;
}

TEST_F(McpTools_Test, CaptureMedia_WindowDisplay_GetsAndPutsTheWindowRoute)
{
    Json::Value settings;
    settings["backend"] = "gpu";
    settings["gpu_available"] = true;
    settings["gpu"] = true;
    settings["crt"] = true;
    settings["crt_profile"] = "crt-lottes";
    for (const char* name : {"none", "basic", "crt-lottes", "shader:crt-royale"})
        settings["crt_profiles"].append(name);
    settings["blending"] = false;
    settings["blending_frames"] = 3;
    settings["blending_weights"] = "exponential";
    _caller->routes["GET /api/v1/emulator/emu-1/video/window"] = {200, settings};
    _caller->routes["PUT /api/v1/emulator/emu-1/video/window"] = {200, settings};

    Json::Value args;
    args["action"] = "window_display";
    mcp::ToolResult read = RunTool(*_registry, "capture_media", args, *_caller);
    ASSERT_FALSE(read.isError) << read.text;
    EXPECT_NE(read.text.find("window gpu on (available), crt crt-lottes, blending off (3 frames, exponential)"),
              std::string::npos)
        << read.text;
    // the words for crt_profile are in the text: an agent may see nothing else
    EXPECT_NE(read.text.find("crt_profiles: none basic crt-lottes shader:crt-royale"), std::string::npos) << read.text;

    // CRT off still names the chosen profile (switching CRT on shows it)
    settings["crt"] = false;
    _caller->routes["GET /api/v1/emulator/emu-1/video/window"] = {200, settings};
    mcp::ToolResult off = RunTool(*_registry, "capture_media", args, *_caller);
    ASSERT_FALSE(off.isError) << off.text;
    EXPECT_NE(off.text.find("crt off (profile crt-lottes)"), std::string::npos) << off.text;

    args["action"] = "window_display_set";
    args["display"]["crt_profile"] = "crt-lottes";
    args["display"]["gpu"] = true;
    mcp::ToolResult set = RunTool(*_registry, "capture_media", args, *_caller);
    ASSERT_FALSE(set.isError) << set.text;
    const auto* call = _caller->Last("PUT", "/api/v1/emulator/emu-1/video/window");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["crt_profile"].asString(), "crt-lottes");
    EXPECT_TRUE(call->body["gpu"].asBool());
    EXPECT_EQ(set.structured["crt_profile"].asString(), "crt-lottes");
}

TEST_F(McpTools_Test, CaptureMedia_WindowDisplay_TextNamesTheNewSettingsAndTheirWords)
{
    Json::Value settings;
    settings["gpu"] = false;
    settings["crt_profile"] = "none";
    settings["blending_weights"] = "exponential";
    settings["blending_decay"] = 0.3;
    settings["fullscreen"] = false;
    settings["scale"] = 3;
    settings["hud"] = true;
    settings["hud_theme"] = "retro_zx";
    for (const char* name : {"dark_glass", "retro_zx"})
        settings["hud_themes"].append(name);
    settings["hud_notices"]["ram-page"] = false;
    settings["hud_notices"]["tape-events"] = true;
    settings["osd_keyboard"] = true;
    settings["osd_keyboard_picture"] = "pentagon";
    settings["osd_keyboard_pictures"].append("pentagon");
    settings["osd_keyboard_style"] = "hybrid";
    for (const char* name : {"photo", "schematic", "hybrid"})
        settings["osd_keyboard_styles"].append(name);
    _caller->routes["GET /api/v1/emulator/emu-1/video/window"] = {200, settings};

    Json::Value args;
    args["action"] = "window_display";
    mcp::ToolResult read = RunTool(*_registry, "capture_media", args, *_caller);
    ASSERT_FALSE(read.isError) << read.text;
    for (const char* part : {"decay 0.3", "scale 3x", "hud on (theme retro_zx)", "keyboard on (pentagon, hybrid)",
                             "hud_themes: dark_glass retro_zx", "osd_keyboard_pictures: pentagon",
                             "osd_keyboard_styles: photo schematic hybrid",
                             "hud_notices (off): ram-page"})
        EXPECT_NE(read.text.find(part), std::string::npos) << part << " in " << read.text;
}

/// The present report's timing and GPU times are in the text: an agent may see nothing else
TEST_F(McpTools_Test, CaptureMedia_WindowDisplay_TextNamesThePresentTiming)
{
    Json::Value settings;
    settings["gpu"] = true;
    Json::Value& present = settings["present"];
    present["presenter"] = "metal";
    present["refresh_hz"]["max"] = 60.0;
    present["clock"] = "audio";
    present["timing"]["delay_clamped"] = true;
    present["timing"]["max_delay_ms"] = 184.32;
    present["timing"]["clamped_frames"] = 1200;
    present["timing"]["early"] = 3;
    present["timing"]["carried"] = 2;
    present["timing"]["cuts"] = 1;
    present["gpu_ms"]["smooth"]["p50"] = 0.4123;
    present["gpu_ms"]["smooth"]["max"] = 1.25;
    present["gpu_ms"]["smooth"]["measured"] = 600;
    present["gpu_ms"]["smooth_cpu"]["p50"] = 3.1;
    present["gpu_ms"]["smooth_cpu"]["max"] = 9.5;
    present["gpu_ms"]["smooth_cpu"]["measured"] = 600;
    present["gpu_ms"]["picture"]["measured"] = 0;
    _caller->routes["GET /api/v1/emulator/emu-1/video/window"] = {200, settings};

    Json::Value args;
    args["action"] = "window_display";
    mcp::ToolResult read = RunTool(*_registry, "capture_media", args, *_caller);
    ASSERT_FALSE(read.isError) << read.text;
    for (const char* part : {"clock audio", "video delay held at 184.3 ms: the sound comes later, the picture leads it (1200 frames)",
                             "3 refreshes before any frame was due, 2 clock steps carried, 1 cuts",
                             "gpu smooth p50 0.41 max 1.25 ms", "smooth refresh (CPU clock) p50 3.1 max 9.5 ms"})
        EXPECT_NE(read.text.find(part), std::string::npos) << part << " in " << read.text;
    EXPECT_EQ(read.text.find("gpu picture"), std::string::npos) << "a pass never measured is left out: " << read.text;

    // In reach: no clamp named
    settings["present"]["timing"]["delay_clamped"] = false;
    _caller->routes["GET /api/v1/emulator/emu-1/video/window"] = {200, settings};
    mcp::ToolResult fits = RunTool(*_registry, "capture_media", args, *_caller);
    ASSERT_FALSE(fits.isError) << fits.text;
    EXPECT_EQ(fits.text.find("video delay held"), std::string::npos) << fits.text;
}

/// Low-latency video asks for each frame at once: the text says so and names neither a lead, nor refreshes late, nor
/// the interpolation it turns off
TEST_F(McpTools_Test, CaptureMedia_WindowDisplay_TextNamesLowLatency)
{
    Json::Value settings;
    settings["gpu"] = true;
    Json::Value& present = settings["present"];
    present["presenter"] = "metal";
    present["refresh_hz"]["max"] = 60.0;
    present["sync"]["mode"] = "interpolate";
    present["clock"] = "latch";
    present["low_latency"] = true;
    present["presented"] = 600;
    present["late"] = 250;
    present["lead_ms"] = 36.7;
    present["error_ms"]["p50"] = 24.75;
    present["error_ms"]["p99"] = 54.34;
    _caller->routes["GET /api/v1/emulator/emu-1/video/window"] = {200, settings};

    Json::Value args;
    args["action"] = "window_display";
    mcp::ToolResult read = RunTool(*_registry, "capture_media", args, *_caller);
    ASSERT_FALSE(read.isError) << read.text;
    for (const char* part : {"low latency: each frame at once", "hand-over to screen p50 24.75 p99 54.34 ms"})
        EXPECT_NE(read.text.find(part), std::string::npos) << part << " in " << read.text;
    for (const char* part : {"a refresh late", "lead 36.7", "video sync interpolate"})
        EXPECT_EQ(read.text.find(part), std::string::npos) << part << " in " << read.text;
}

/// Back-pressure of a queuing presenter: the frames held for a refresh already taken and those given up are in the
/// text an agent reads; none held, no words about it
TEST_F(McpTools_Test, CaptureMedia_WindowDisplay_TextNamesTheFramesHeldForATakenRefresh)
{
    Json::Value settings;
    Json::Value& present = settings["present"];
    present["presenter"] = "metal";
    present["refresh_hz"]["max"] = 60.0;
    present["clock"] = "audio";
    present["presented"] = 600;
    present["back_pressure"]["held"] = 0;
    present["back_pressure"]["pool"] = 0;
    present["back_pressure"]["gave_way"] = 0;
    _caller->routes["GET /api/v1/emulator/emu-1/video/window"] = {200, settings};
    Json::Value args;
    args["action"] = "window_display";
    mcp::ToolResult none = RunTool(*_registry, "capture_media", args, *_caller);
    ASSERT_FALSE(none.isError) << none.text;
    EXPECT_EQ(none.text.find("held for a refresh"), std::string::npos) << none.text;

    settings["present"]["back_pressure"]["held"] = 120;
    settings["present"]["back_pressure"]["pool"] = 30;
    settings["present"]["back_pressure"]["gave_way"] = 95;
    _caller->routes["GET /api/v1/emulator/emu-1/video/window"] = {200, settings};
    mcp::ToolResult held = RunTool(*_registry, "capture_media", args, *_caller);
    ASSERT_FALSE(held.isError) << held.text;
    EXPECT_NE(held.text.find("120 frames held for a refresh taken or the presenter's pool full (30 for the pool, 95 "
                             "gave way to a newer one)"),
              std::string::npos)
        << held.text;
}

/// The software screen times its paints: the text gives them as such, without a refresh grid, a lead or a sound offset
TEST_F(McpTools_Test, CaptureMedia_WindowDisplay_TextNamesTheSoftwareScreensPaintTimes)
{
    Json::Value settings;
    Json::Value& present = settings["present"];
    present["presenter"] = "software";
    present["refresh_hz"]["max"] = 60.0;
    present["clock"] = "audio";
    present["timed_at"] = "paint";
    present["presented"] = 480;
    present["dropped"] = 3;
    present["error_ms"]["p50"] = 4.25;
    present["error_ms"]["p99"] = 11.5;
    _caller->routes["GET /api/v1/emulator/emu-1/video/window"] = {200, settings};

    Json::Value args;
    args["action"] = "window_display";
    mcp::ToolResult read = RunTool(*_registry, "capture_media", args, *_caller);
    ASSERT_FALSE(read.isError) << read.text;
    EXPECT_NE(read.text.find("480 new frames painted, 3 skipped, painted vs asked p50 4.25 p99 11.5 ms (paint times, "
                             "not the screen)"),
              std::string::npos)
        << read.text;
    for (const char* part : {"a refresh late", "off the beat", "screen to sound"})
        EXPECT_EQ(read.text.find(part), std::string::npos) << part << " in " << read.text;

    // Low latency: the time asked for is the latch
    settings["present"]["low_latency"] = true;
    settings["present"]["clock"] = "latch";
    _caller->routes["GET /api/v1/emulator/emu-1/video/window"] = {200, settings};
    mcp::ToolResult low = RunTool(*_registry, "capture_media", args, *_caller);
    ASSERT_FALSE(low.isError) << low.text;
    EXPECT_NE(low.text.find("made to painted p50 4.25"), std::string::npos) << low.text;
}

TEST_F(McpTools_Test, CaptureMedia_WindowDisplay_TextNamesTheVrrSupport)
{
    Json::Value settings;
    settings["gpu"] = true;
    Json::Value& present = settings["present"];
    present["presenter"] = "gl-timed";
    present["refresh_hz"]["max"] = 60.0;
    present["vrr"] = false;
    present["vrr_support"]["state"] = "unknown";
    present["vrr_support"]["reason"] = "Wayland: the compositor decides";
    _caller->routes["GET /api/v1/emulator/emu-1/video/window"] = {200, settings};

    Json::Value args;
    args["action"] = "window_display";
    mcp::ToolResult read = RunTool(*_registry, "capture_media", args, *_caller);
    ASSERT_FALSE(read.isError) << read.text;
    for (const char* part : {"on the refresh grid (vsync)", "VRR support unknown (Wayland: the compositor decides)"})
        EXPECT_NE(read.text.find(part), std::string::npos) << part << " in " << read.text;

    // A display that can follow the frames needs no word
    settings["present"]["vrr"] = true;
    settings["present"]["vrr_support"]["state"] = "yes";
    settings["present"]["vrr_support"]["reason"] = "";
    _caller->routes["GET /api/v1/emulator/emu-1/video/window"] = {200, settings};
    mcp::ToolResult yes = RunTool(*_registry, "capture_media", args, *_caller);
    ASSERT_FALSE(yes.isError) << yes.text;
    EXPECT_NE(yes.text.find("each frame at its time (vrr)"), std::string::npos) << yes.text;
    EXPECT_EQ(yes.text.find("VRR support"), std::string::npos) << yes.text;
}

TEST_F(McpTools_Test, CaptureMedia_CrtParamsAndViewport_UseTheirRoutes)
{
    Json::Value params;
    params["profile"] = "basic";
    params["kind"] = "profile";
    Json::Value curvature;
    curvature["name"] = "curvature";
    curvature["value"] = 0.02;
    curvature["minimum"] = 0.0;
    curvature["maximum"] = 0.5;
    curvature["step"] = 0.01;
    params["parameters"].append(curvature);
    _caller->routes["GET /api/v1/emulator/emu-1/video/window/crt_params"] = {200, params};
    _caller->routes["PUT /api/v1/emulator/emu-1/video/window/crt_params"] = {200, params};

    Json::Value args;
    args["action"] = "window_crt_params";
    mcp::ToolResult read = RunTool(*_registry, "capture_media", args, *_caller);
    ASSERT_FALSE(read.isError) << read.text;
    EXPECT_NE(read.text.find("curvature = 0.02 (0..0.5, step 0.01)"), std::string::npos) << read.text;

    args["action"] = "window_crt_params_set";
    mcp::ToolResult missing = RunTool(*_registry, "capture_media", args, *_caller);
    EXPECT_TRUE(missing.isError) << "needs crt_params";
    args["crt_params"]["steps"]["curvature"] = 2;
    mcp::ToolResult set = RunTool(*_registry, "capture_media", args, *_caller);
    ASSERT_FALSE(set.isError) << set.text;
    const auto* call = _caller->Last("PUT", "/api/v1/emulator/emu-1/video/window/crt_params");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["steps"]["curvature"].asInt(), 2);

    Json::Value viewport;
    viewport["overscan"] = true;
    viewport["viewport"] = "standard";
    viewport["display"] = "352x288";
    viewport["framebuffer"] = "384x304";
    _caller->routes["PUT /api/v1/emulator/emu-1/video/viewport"] = {200, viewport};
    Json::Value crop;
    crop["action"] = "viewport_set";
    crop["viewport"] = "standard";
    mcp::ToolResult cropped = RunTool(*_registry, "capture_media", crop, *_caller);
    ASSERT_FALSE(cropped.isError) << cropped.text;
    EXPECT_NE(cropped.text.find("overscan on, viewport standard (352x288 of 384x304)"), std::string::npos)
        << cropped.text;
    EXPECT_EQ(_caller->Last("PUT", "/api/v1/emulator/emu-1/video/viewport")->body["viewport"].asString(), "standard");
}

TEST_F(McpTools_Test, CaptureMedia_WindowDisplaySet_NeedsDisplayAndReportsNoWindow)
{
    Json::Value args;
    args["action"] = "window_display_set";
    mcp::ToolResult missing = RunTool(*_registry, "capture_media", args, *_caller);
    EXPECT_TRUE(missing.isError);
    EXPECT_FALSE(_caller->Saw("PUT", "/api/v1/emulator/emu-1/video/window"));

    Json::Value error;
    error["error"] = "No window: the display settings exist only in the GUI (unreal-qt)";
    error["kind"] = "no-window";
    _caller->routes["PUT /api/v1/emulator/emu-1/video/window"] = {409, error};
    args["display"]["crt"] = true;
    mcp::ToolResult headless = RunTool(*_registry, "capture_media", args, *_caller);
    EXPECT_TRUE(headless.isError);
    EXPECT_NE(headless.text.find("HTTP 409"), std::string::npos) << headless.text;
    EXPECT_NE(headless.text.find("only in the GUI"), std::string::npos) << headless.text;
}

TEST_F(McpTools_Test, CaptureMedia_WindowRecord_StartsRunsFramesAndStops)
{
    Json::Value status;
    status["recording"] = true;
    status["path"] = "/tmp/demo.mov";
    status["keyboard"] = "pentagon2plus";
    status["frames"] = 0;
    status["width"] = 3840;
    status["height"] = 2160;
    status["fps"] = 48.828125;
    status["audio"] = true;
    status["sample_rate"] = 44100;
    _caller->routes["POST /api/v1/emulator/emu-1/video/window/record"] = {200, status};
    status["frames"] = 50;
    status["ran"] = 50;
    _caller->routes["POST /api/v1/emulator/emu-1/video/window/record/frames"] = {200, status};
    status["recording"] = false;
    _caller->routes["POST /api/v1/emulator/emu-1/video/window/record/stop"] = {200, status};

    Json::Value args;
    args["action"] = "window_record_start";
    args["filename"] = "/tmp/demo.mov";
    args["keyboard"] = "pentagon2plus";
    args["picture_height"] = 1080;
    args["hardware"] = true;
    args["fit"] = true;
    args["scale"] = 2;
    args["width"] = 3840;
    args["height"] = 2160;
    args["layout"] = "side";
    args["audio"] = "aac";
    mcp::ToolResult start = RunTool(*_registry, "capture_media", args, *_caller);
    ASSERT_FALSE(start.isError) << start.text;
    const auto* call = _caller->Last("POST", "/api/v1/emulator/emu-1/video/window/record");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["path"].asString(), "/tmp/demo.mov");
    EXPECT_EQ(call->body["keyboard"].asString(), "pentagon2plus");
    EXPECT_EQ(call->body["picture_height"].asInt(), 1080);
    EXPECT_TRUE(call->body["hardware"].asBool());
    EXPECT_TRUE(call->body["fit"].asBool());
    EXPECT_EQ(call->body["layout"].asString(), "side");
    EXPECT_TRUE(call->body["audio"].asBool()) << "a codec word means a sound track";
    // the text alone tells an agent the file, its size, the keyboard and what to do next
    EXPECT_NE(start.text.find("window recording to /tmp/demo.mov: 3840x2160 at 48.828 fps, sound 44100 Hz, 0 frames, keyboard pentagon2plus"),
              std::string::npos)
        << start.text;
    EXPECT_NE(start.text.find("window_record_frames"), std::string::npos) << start.text;

    Json::Value frames;
    frames["action"] = "window_record_frames";
    mcp::ToolResult missing = RunTool(*_registry, "capture_media", frames, *_caller);
    EXPECT_TRUE(missing.isError);
    frames["frames"] = 50;
    mcp::ToolResult ran = RunTool(*_registry, "capture_media", frames, *_caller);
    ASSERT_FALSE(ran.isError) << ran.text;
    EXPECT_EQ(_caller->Last("POST", "/api/v1/emulator/emu-1/video/window/record/frames")->body["frames"].asInt(), 50);
    EXPECT_NE(ran.text.find("ran 50 frames, window recording to /tmp/demo.mov: 3840x2160 at 48.828 fps, sound 44100 Hz, 50 frames"), std::string::npos)
        << ran.text;

    Json::Value stop;
    stop["action"] = "window_record_stop";
    mcp::ToolResult stopped = RunTool(*_registry, "capture_media", stop, *_caller);
    ASSERT_FALSE(stopped.isError) << stopped.text;
    EXPECT_NE(stopped.text.find("window recording off, last /tmp/demo.mov"), std::string::npos) << stopped.text;

    args["audio"] = "none";
    RunTool(*_registry, "capture_media", args, *_caller);
    EXPECT_FALSE(_caller->Last("POST", "/api/v1/emulator/emu-1/video/window/record")->body["audio"].asBool());
}

TEST_F(McpTools_Test, CaptureMedia_WindowRecord_NeedsAFileAndReportsErrors)
{
    Json::Value args;
    args["action"] = "window_record_start";
    mcp::ToolResult missing = RunTool(*_registry, "capture_media", args, *_caller);
    EXPECT_TRUE(missing.isError);
    EXPECT_FALSE(_caller->Saw("POST", "/api/v1/emulator/emu-1/video/window/record"));

    Json::Value error;
    error["error"] = "Pause the machine first: it runs frame by frame here";
    error["kind"] = "not-paused";
    _caller->routes["POST /api/v1/emulator/emu-1/video/window/record/frames"] = {409, error};
    Json::Value frames;
    frames["action"] = "window_record_frames";
    frames["frames"] = 10;
    mcp::ToolResult running = RunTool(*_registry, "capture_media", frames, *_caller);
    EXPECT_TRUE(running.isError);
    EXPECT_NE(running.text.find("HTTP 409"), std::string::npos) << running.text;
    EXPECT_NE(running.text.find("Pause the machine first"), std::string::npos) << running.text;
}

// ===========================================================================
// time_travel (TD-4 — agent bookmarks)
// ===========================================================================

TEST_F(McpTools_Test, TimeTravel_Status_GetsTTDStatus)
{
    _caller->routes["GET /api/v1/emulator/emu-1/ttd/status"] = {200, Json::Value(Json::objectValue)};

    Json::Value args;
    args["action"] = "status";
    mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_TRUE(_caller->Saw("GET", "/api/v1/emulator/emu-1/ttd/status"));
}

TEST_F(McpTools_Test, TimeTravel_BookmarkAdd_PostsLabelAndFrame)
{
    _caller->routes["POST /api/v1/emulator/emu-1/ttd/bookmarks"] = {201, Json::Value(Json::objectValue)};

    Json::Value args;
    args["action"] = "bookmark_add";
    args["label"] = "umt entry";
    args["frame"] = 42;
    args["tinframe"] = 300;
    mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    const FakeApiCaller::RecordedCall* call = _caller->Last("POST", "/api/v1/emulator/emu-1/ttd/bookmarks");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["label"].asString(), "umt entry");
    EXPECT_EQ(call->body["frame"].asUInt(), 42u);
    EXPECT_EQ(call->body["tinframe"].asUInt(), 300u);
}

TEST_F(McpTools_Test, TimeTravel_BookmarkAdd_NoFrame_IsMarkHere)
{
    // Mark-here: no frame in args → no frame in the body; the WebAPI places
    // the bookmark at the current position.
    _caller->routes["POST /api/v1/emulator/emu-1/ttd/bookmarks"] = {201, Json::Value(Json::objectValue)};

    Json::Value args;
    args["action"] = "bookmark_add";
    args["label"] = "here";
    mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    const FakeApiCaller::RecordedCall* call = _caller->Last("POST", "/api/v1/emulator/emu-1/ttd/bookmarks");
    ASSERT_NE(call, nullptr);
    EXPECT_FALSE(call->body.isMember("frame"));
    EXPECT_FALSE(call->body.isMember("tinframe"));
}

TEST_F(McpTools_Test, TimeTravel_BookmarkAdd_MissingLabel_RejectsBeforeAnyCall)
{
    Json::Value args;
    args["action"] = "bookmark_add";
    mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);

    EXPECT_TRUE(result.isError);
    EXPECT_NE(result.text.find("label"), std::string::npos);
    // Rejected before target resolution — no HTTP call was made.
    EXPECT_TRUE(_caller->calls.empty());
}

TEST_F(McpTools_Test, TimeTravel_BookmarkList_FormatsEntriesAndBarrierNote)
{
    Json::Value bm1;
    bm1["frame"] = 5;
    bm1["tinframe"] = 0;
    bm1["label"] = "boot";
    Json::Value bm2;
    bm2["frame"] = 9;
    bm2["tinframe"] = 300;
    bm2["label"] = "umt entry";
    Json::Value body;
    body["count"] = 2;
    body["bookmarks"].append(bm1);
    body["bookmarks"].append(bm2);
    // The lines are the server's (text=true): the MCP text passes them on with the advisory note
    body["text"] = "2 bookmark(s):\n'boot' f5+0\n'umt entry' f9+300 [unpack]: PC #8000 di - the unpacker starts\n";
    _caller->routes["GET /api/v1/emulator/emu-1/ttd/bookmarks?text=true"] = {200, body};

    Json::Value args;
    args["action"] = "bookmark_list";
    mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("2 bookmark(s)"), std::string::npos);
    EXPECT_NE(result.text.find("'boot'"), std::string::npos);
    EXPECT_NE(result.text.find("'umt entry'"), std::string::npos);
    EXPECT_NE(result.text.find("the unpacker starts"), std::string::npos);
    EXPECT_EQ(result.structured["bookmarks"].size(), 2u);
    // The advisory contract is part of the tool's own output.
    EXPECT_NE(result.text.find("never a replay barrier"), std::string::npos);
}

TEST_F(McpTools_Test, TimeTravel_BookmarkNote_PutsTheEditToTheLabel)
{
    Json::Value reply;
    reply["updated"] = true;
    reply["text"] = "Bookmark 'umt entry' f9+300 [unpack]: PC #8000 di - starts\nthen jumps";
    _caller->routes["PUT /api/v1/emulator/emu-1/ttd/bookmarks/umt%20entry"] = {200, reply};

    Json::Value args;
    args["action"] = "bookmark_note";
    args["label"] = "umt entry";
    args["note"] = "then jumps";
    args["append"] = true;
    args["add_tags"].append("unpack");
    mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("then jumps"), std::string::npos);
    ASSERT_FALSE(_caller->calls.empty());
    EXPECT_EQ(_caller->calls.back().path, "/api/v1/emulator/emu-1/ttd/bookmarks/umt%20entry");
    EXPECT_EQ(_caller->calls.back().body["note"].asString(), "then jumps");
    EXPECT_TRUE(_caller->calls.back().body["append"].asBool());
    EXPECT_EQ(_caller->calls.back().body["add_tags"][0].asString(), "unpack");
    EXPECT_FALSE(_caller->calls.back().body.isMember("label")) << "the label is in the path";
}

TEST_F(McpTools_Test, TimeTravel_BookmarkExport_ReturnsTheTextAndTheFile)
{
    Json::Value reply;
    reply["format"] = "markdown";
    reply["count"] = 1;
    reply["text"] = "## Game\n\n### boot (`f5+0`)\n";
    reply["path"] = "/tmp/w.md";
    reply["bytes"] = 30;
    _caller->routes["POST /api/v1/emulator/emu-1/ttd/export-bookmarks"] = {200, reply};

    Json::Value args;
    args["action"] = "bookmark_export";
    args["format"] = "markdown";
    args["title"] = "Game";
    args["path"] = "/tmp/w.md";
    mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("### boot"), std::string::npos);
    EXPECT_NE(result.text.find("written to /tmp/w.md, 30 bytes"), std::string::npos);
    EXPECT_EQ(_caller->calls.back().body["title"].asString(), "Game");
}

TEST_F(McpTools_Test, TimeTravel_BookmarkDelete_UrlEncodesLabelInPath)
{
    _caller->routes["DELETE /api/v1/emulator/emu-1/ttd/bookmarks/umt%20entry"] = {200, Json::Value(Json::objectValue)};

    Json::Value args;
    args["action"] = "bookmark_delete";
    args["label"] = "umt entry";
    mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_TRUE(_caller->Saw("DELETE", "/api/v1/emulator/emu-1/ttd/bookmarks/umt%20entry"));
}

TEST_F(McpTools_Test, TimeTravel_SeekBookmark_PostsBookmarkField)
{
    _caller->routes["POST /api/v1/emulator/emu-1/ttd/seek"] = {200, Json::Value(Json::objectValue)};

    Json::Value args;
    args["action"] = "seek_bookmark";
    args["label"] = "umt entry";
    mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    const FakeApiCaller::RecordedCall* call = _caller->Last("POST", "/api/v1/emulator/emu-1/ttd/seek");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["bookmark"].asString(), "umt entry");
    EXPECT_FALSE(call->body.isMember("frame"));
}

// ===========================================================================
// time_travel (TTD branches)
// ===========================================================================

namespace
{
Json::Value BranchRow(uint64_t id, const std::string& name, bool active)
{
    Json::Value b;
    b["id"] = static_cast<Json::UInt64>(id);
    b["guid"] = "00000000-0000-0000-0000-00000000000" + std::to_string(id % 10);
    b["name"] = name;
    b["parent"] = id == 0 ? Json::Value() : Json::Value(0);
    if (id != 0)
    {
        b["fork"]["frame"] = 108;
        b["fork"]["tinframe"] = 0;
    }
    else
    {
        b["fork"] = Json::Value();
    }
    b["end"]["frame"] = 120;
    b["end"]["tinframe"] = 0;
    b["length"] = 12;
    b["created_by"] = "user";
    b["tags"] = Json::Value(Json::arrayValue);
    b["note"] = "";
    b["pinned"] = false;
    b["active"] = active;
    return b;
}
}  // namespace

TEST_F(McpTools_Test, TimeTravel_BranchList_NamesTheActiveBranchAndTheLineage)
{
    Json::Value body;
    body["branches"].append(BranchRow(0, "trunk", true));
    body["branches"].append(BranchRow(1, "resume 1", false));
    body["branches"][1]["tags"].append("boss");
    body["branches"][1]["pinned"] = true;
    body["total"] = 2;
    body["count"] = 2;
    body["active"] = 0;
    body["viewed"] = 0;
    body["lineage"][0]["branch"] = 0;
    body["lineage"][0]["from"]["frame"] = 100;
    body["lineage"][0]["from"]["tinframe"] = 0;
    _caller->routes["GET /api/v1/emulator/emu-1/ttd/branches?tag=boss"] = {200, body};

    Json::Value args;
    args["action"] = "branch_list";
    args["tag"] = "boss";
    mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("2 branch(es) on emu-1, active 'trunk'"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("* 'trunk' (id 0)"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("'resume 1' (id 1) - 12 frames, forked at frame 108"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("[boss] pinned"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("Lineage: 'trunk'"), std::string::npos) << result.text;
    EXPECT_EQ(result.structured["branches"].size(), 2u);
}

TEST_F(McpTools_Test, TimeTravel_BranchList_SummarisesPastTwentyRows)
{
    // An agent may see only the text: 30 rows become 20 lines and a count of the rest
    Json::Value body;
    for (uint64_t i = 0; i < 30; i++)
        body["branches"].append(BranchRow(i, i == 0 ? "trunk" : "resume " + std::to_string(i), i == 0));
    body["total"] = 30;
    body["count"] = 30;
    body["active"] = 0;
    body["viewed"] = 0;
    _caller->routes["GET /api/v1/emulator/emu-1/ttd/branches"] = {200, body};

    Json::Value args;
    args["action"] = "branch_list";
    mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("'resume 19' (id 19)"), std::string::npos) << result.text;
    EXPECT_EQ(result.text.find("'resume 20' (id 20)"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("... 10 more (response_format \"json\" lists them all)"), std::string::npos) << result.text;
    EXPECT_EQ(result.structured["branches"].size(), 30u);
}

TEST_F(McpTools_Test, TimeTravel_BranchList_WithoutBranchesSaysTheHistoryIsOneLine)
{
    Json::Value body;
    body["branches"] = Json::Value(Json::arrayValue);
    body["total"] = 0;
    body["count"] = 1;
    body["active"] = 0;
    body["viewed"] = 0;
    _caller->routes["GET /api/v1/emulator/emu-1/ttd/branches"] = {200, body};

    Json::Value args;
    args["action"] = "branch_list";
    mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("No branches on emu-1"), std::string::npos) << result.text;
}

TEST_F(McpTools_Test, TimeTravel_BranchSwitch_PostsTheMomentAndNamesTheBranch)
{
    Json::Value reply;
    reply["switched"] = true;
    reply["branch"] = BranchRow(1, "resume 1", true);
    reply["state"] = "detached";
    reply["text"] = "Switched to branch 'resume 1' at frame 115\n";
    _caller->routes["POST /api/v1/emulator/emu-1/ttd/branches/resume%201/switch"] = {200, reply};

    Json::Value args;
    args["action"] = "branch_switch";
    args["branch"] = "resume 1";
    args["frame"] = 115;
    mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("Switched to branch 'resume 1' at frame 115 on emu-1"), std::string::npos) << result.text;
    const FakeApiCaller::RecordedCall* call =
        _caller->Last("POST", "/api/v1/emulator/emu-1/ttd/branches/resume%201/switch");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["frame"].asUInt(), 115u);
    EXPECT_FALSE(call->body.isMember("branch")) << "the branch is in the path";
}

TEST_F(McpTools_Test, TimeTravel_BranchUpdate_PatchesNameTagsAndPin)
{
    Json::Value reply;
    reply["updated"] = true;
    reply["branch"] = BranchRow(1, "boss fight", false);
    reply["branch"]["pinned"] = true;
    _caller->routes["PATCH /api/v1/emulator/emu-1/ttd/branches/1"] = {200, reply};

    Json::Value args;
    args["action"] = "branch_update";
    args["branch"] = 1;
    args["rename"] = "boss fight";
    args["pinned"] = true;
    args["add_tags"].append("boss");
    mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("'boss fight' (id 1)"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("pinned"), std::string::npos) << result.text;
    const FakeApiCaller::RecordedCall* call = _caller->Last("PATCH", "/api/v1/emulator/emu-1/ttd/branches/1");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["name"].asString(), "boss fight") << "rename is the branch's name";
    EXPECT_TRUE(call->body["pinned"].asBool());
    EXPECT_EQ(call->body["add_tags"][0].asString(), "boss");
}

/// The branch's color goes through as given (an index, -1 clears) and the answer's text names it
TEST_F(McpTools_Test, TimeTravel_BranchUpdate_PassesTheColor)
{
    Json::Value reply;
    reply["updated"] = true;
    reply["branch"] = BranchRow(1, "boss fight", false);
    reply["branch"]["color"] = 7;
    _caller->routes["PATCH /api/v1/emulator/emu-1/ttd/branches/1"] = {200, reply};

    Json::Value args;
    args["action"] = "branch_update";
    args["branch"] = 1;
    args["color"] = 7;
    mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("color 7"), std::string::npos) << result.text;
    const FakeApiCaller::RecordedCall* call = _caller->Last("PATCH", "/api/v1/emulator/emu-1/ttd/branches/1");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["color"].asInt(), 7);

    args["color"] = -1;
    reply["branch"]["color"] = Json::Value();
    _caller->routes["PATCH /api/v1/emulator/emu-1/ttd/branches/1"] = {200, reply};
    result = RunTool(*_registry, "time_travel", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_EQ(result.text.find("color"), std::string::npos) << "no color, no word: " << result.text;
    call = _caller->Last("PATCH", "/api/v1/emulator/emu-1/ttd/branches/1");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["color"].asInt(), -1);
}

TEST_F(McpTools_Test, TimeTravel_BranchDelete_ForceInTheQueryAndNamesWhatWent)
{
    Json::Value reply;
    reply["deleted"] = true;
    reply["removed"].append(1);
    reply["removed"].append(2);
    reply["removed_names"].append("resume 1");
    reply["removed_names"].append("resume 2");
    reply["text"] = "Deleted 'resume 1', 'resume 2'\n";
    _caller->routes["DELETE /api/v1/emulator/emu-1/ttd/branches/resume%201?force=true"] = {200, reply};

    Json::Value args;
    args["action"] = "branch_delete";
    args["branch"] = "resume 1";
    args["force"] = true;
    mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("Deleted 'resume 1', 'resume 2' on emu-1 (2 branches removed)"), std::string::npos)
        << result.text;
}

TEST_F(McpTools_Test, TimeTravel_BranchActions_WithoutBranchRejectBeforeAnyCall)
{
    for (const char* action : {"branch_info", "branch_switch", "branch_update", "branch_delete"})
    {
        Json::Value args;
        args["action"] = action;
        mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);
        EXPECT_TRUE(result.isError) << action;
        EXPECT_NE(result.text.find("requires 'branch'"), std::string::npos) << result.text;
    }
    EXPECT_TRUE(_caller->calls.empty());
}

TEST_F(McpTools_Test, TimeTravel_BranchCreate_PostsTheProbeAsMcpAndCapsTheText)
{
    Json::Value reply;
    reply["created"] = true;
    reply["branch"] = BranchRow(2, "probe", false);
    reply["state"] = "detached";
    std::string text = "Created branch 'probe' (2) at frame 110\nRan 5 frames\n";
    for (int i = 0; i < 30; ++i)
        text += "Read #" + std::to_string(6000 + i) + ": 00\n";
    reply["text"] = text;
    _caller->routes["POST /api/v1/emulator/emu-1/ttd/branches"] = {200, reply};

    Json::Value args;
    args["action"] = "branch_create";
    args["name"] = "probe";
    args["frame"] = 110;
    args["run"] = "r1";
    args["run_frames"] = 5;
    args["input"].append("0:a:3");
    args["read"].append("0x6000:2");
    args["go_back"] = true;
    mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("Created branch 'probe'"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("12 more line(s) (response_format \"json\" lists them all)"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("(on emu-1, state detached)"), std::string::npos) << result.text;
    const FakeApiCaller::RecordedCall* call = _caller->Last("POST", "/api/v1/emulator/emu-1/ttd/branches");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["created_by"].asString(), "mcp");
    EXPECT_EQ(call->body["name"].asString(), "probe");
    EXPECT_EQ(call->body["run_frames"].asUInt(), 5u);
    EXPECT_EQ(call->body["input"][0].asString(), "0:a:3");
    EXPECT_EQ(call->body["read"][0].asString(), "0x6000:2");
    EXPECT_TRUE(call->body["go_back"].asBool());
}

TEST_F(McpTools_Test, TimeTravel_BranchCreate_AMediaDecisionIsNamed)
{
    Json::Value reply;
    reply["created"] = false;
    reply["needs_decision"] = true;
    reply["text"] = "The disk in A: changed after that moment.";
    _caller->routes["POST /api/v1/emulator/emu-1/ttd/branches"] = {200, reply};

    Json::Value args;
    args["action"] = "branch_create";
    mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("No branch created on emu-1"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("media 'empty' or 'keep'"), std::string::npos) << result.text;
}

TEST_F(McpTools_Test, TimeTravel_BranchInfoAndPrune_ReachTheirRoutes)
{
    Json::Value info;
    info["branch"] = BranchRow(1, "probe", false);
    info["text"] = "Branch 'probe' (1)\nChildren: none\n";
    _caller->routes["GET /api/v1/emulator/emu-1/ttd/branches/probe"] = {200, info};
    Json::Value args;
    args["action"] = "branch_info";
    args["branch"] = "probe";
    mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_EQ(result.text, "Branch 'probe' (1)\nChildren: none");

    Json::Value pruned;
    pruned["dry_run"] = true;
    pruned["text"] = "Would delete 'probe'\n1 would go, 5 frames\n";
    _caller->routes["POST /api/v1/emulator/emu-1/ttd/branches/prune"] = {200, pruned};
    Json::Value prune;
    prune["action"] = "branch_prune";
    prune["run"] = "r1";
    prune["min_length"] = 3;
    result = RunTool(*_registry, "time_travel", prune, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("Would delete 'probe'"), std::string::npos) << result.text;
    const FakeApiCaller::RecordedCall* call = _caller->Last("POST", "/api/v1/emulator/emu-1/ttd/branches/prune");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["run"].asString(), "r1");
    EXPECT_EQ(call->body["min_length"].asUInt(), 3u);
    EXPECT_FALSE(call->body.isMember("dry_run")) << "the default (true) is the core's";
}

TEST_F(McpTools_Test, TimeTravel_DumpLineage_PostsTheFlag)
{
    Json::Value dumped;
    dumped["ok"] = true;
    dumped["path"] = "/tmp/s.ttd";
    dumped["bytes"] = 4096;
    _caller->routes["POST /api/v1/emulator/emu-1/ttd/dump"] = {200, dumped};

    Json::Value args;
    args["action"] = "dump";
    args["path"] = "/tmp/s.ttd";
    args["lineage"] = true;
    mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("the active lineage only"), std::string::npos) << result.text;
    const FakeApiCaller::RecordedCall* call = _caller->Last("POST", "/api/v1/emulator/emu-1/ttd/dump");
    ASSERT_NE(call, nullptr);
    EXPECT_TRUE(call->body["lineage"].asBool());
}

TEST_F(McpTools_Test, TimeTravel_Status_NamesTheActiveBranch)
{
    Json::Value status;
    status["ttd_available"] = true;
    status["state"] = "detached";
    status["checkpoint_count"] = 3;
    status["branch"]["id"] = 1;
    status["branch"]["name"] = "resume 1";
    status["viewed_branch"]["id"] = 0;
    status["viewed_branch"]["name"] = "trunk";
    status["branch_count"] = 2;
    _caller->routes["GET /api/v1/emulator/emu-1/ttd/status"] = {200, status};

    Json::Value args;
    args["action"] = "status";
    mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("on branch 'resume 1' (2 branches, the current moment on 'trunk')"), std::string::npos)
        << result.text;
}

// ===========================================================================
// time_travel (TD-1 — full TTD surface)
// ===========================================================================

TEST_F(McpTools_Test, TimeTravel_Status_SummarizesSession)
{
    Json::Value status;
    status["ttd_available"] = true;
    status["state"] = "recording";
    status["session_start_frame"] = 10;
    status["current_end_frame"] = 70;
    status["checkpoint_count"] = 61;
    status["write_journal_enabled"] = true;
    _caller->routes["GET /api/v1/emulator/emu-1/ttd/status"] = {200, status};

    Json::Value args;
    args["action"] = "status";
    mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("recording, frames 10..70, 61 checkpoint(s)"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("1x"), std::string::npos) << "the recording speed lock is part of the summary: " << result.text;
    EXPECT_EQ(result.structured["checkpoint_count"].asUInt(), 61u);
}

TEST_F(McpTools_Test, TimeTravel_Start_PostsJournalAndReportsIt)
{
    Json::Value reply;
    reply["started"] = true;
    reply["already_active"] = false;
    reply["state"] = "recording";
    reply["write_journal_enabled"] = true;
    _caller->routes["POST /api/v1/emulator/emu-1/ttd/start"] = {200, reply};

    Json::Value args;
    args["action"] = "start";
    args["journal"] = true;
    mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    const FakeApiCaller::RecordedCall* call = _caller->Last("POST", "/api/v1/emulator/emu-1/ttd/start");
    ASSERT_NE(call, nullptr);
    EXPECT_TRUE(call->body["journal"].asBool());
    EXPECT_NE(result.text.find("recording started"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("write journal on"), std::string::npos) << result.text;
}

/// probe_frames posts the probes as given and lists every probe's frames in the text (a condition error too); no
/// probes is refused before any call
TEST_F(McpTools_Test, TimeTravel_ProbeFrames_PostsTheProbesAndListsTheFrames)
{
    Json::Value reply;
    reply["from_frame"] = 2;
    reply["to_frame"] = 40;
    reply["replayed_frames"] = 30;
    reply["pruned_frames"] = 9;
    reply["truncated"] = true;
    reply["next_from_frame"] = 41;
    reply["barrier_frames"].append(12);
    reply["blocked_by_marker"]["kind"] = "tape_control";
    reply["blocked_by_marker"]["reason"] = "tape play";
    reply["blocked_by_marker"]["frame"] = 12;
    reply["blocked_by_marker"]["tinframe"] = 100;
    Json::Value shot;
    shot["probe"] = "exec";
    shot["address"] = "0x8A14";
    shot["page"] = 3;
    shot["frame_count"] = 4;
    shot["hit_count"] = 5;
    shot["truncated"] = false;
    for (int f : {3, 4, 5, 20})
        shot["frames"].append(f);
    for (int h : {1, 2, 1, 1})
        shot["hits"].append(h);
    reply["probes"].append(shot);
    Json::Value died;
    died["probe"] = "write";
    died["address"] = "0x5F20";
    died["if"] = "VAL ==";
    died["error"] = "expected an operand";
    died["frame_count"] = 0;
    died["hit_count"] = 0;
    died["frames"] = Json::Value(Json::arrayValue);
    died["hits"] = Json::Value(Json::arrayValue);
    died["truncated"] = false;
    reply["probes"].append(died);
    _caller->routes["POST /api/v1/emulator/emu-1/ttd/probe-frames"] = {200, reply};

    Json::Value args;
    args["action"] = "probe_frames";
    Json::Value probe;
    probe["probe"] = "exec";
    probe["address"] = "0x8A14";
    probe["page"] = 3;
    args["probes"].append(probe);
    args["from_frame"] = 2;
    args["limit"] = 4;
    mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    const FakeApiCaller::RecordedCall* call = _caller->Last("POST", "/api/v1/emulator/emu-1/ttd/probe-frames");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["probes"][0]["address"].asString(), "0x8A14");
    EXPECT_EQ(call->body["probes"][0]["page"].asUInt(), 3u);
    EXPECT_EQ(call->body["from_frame"].asUInt64(), 2u);
    EXPECT_EQ(call->body["limit"].asUInt(), 4u);
    EXPECT_NE(result.text.find("Frames 2..40: 30 replayed, 9 ruled out"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("exec 0x8A14 page 3: 4 frame(s), 5 hit(s); frames 3-5, 20"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("write 0x5F20 if VAL ==: not armed - expected an operand"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("Not searched: 1 frame(s)"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("from_frame=41"), std::string::npos) << result.text;

    const size_t before = _caller->calls.size();
    args = Json::Value();
    args["action"] = "probe_frames";
    result = RunTool(*_registry, "time_travel", args, *_caller);
    EXPECT_TRUE(result.isError);
    EXPECT_NE(result.text.find("requires 'probes'"), std::string::npos) << result.text;
    EXPECT_EQ(_caller->calls.size(), before);
}

TEST_F(McpTools_Test, TimeTravel_JournalOnAndBuild_PostAndSummarizeTheSpans)
{
    Json::Value spans(Json::arrayValue);
    Json::Value span;
    span["from_frame"] = 10;
    span["from_tinframe"] = 0;
    span["to_frame"] = 40;
    span["to_tinframe"] = 3;
    spans.append(span);
    Json::Value state;
    state["write_journal_enabled"] = true;
    state["write_journal_complete"] = false;
    state["write_journal_segments"] = spans;
    _caller->routes["POST /api/v1/emulator/emu-1/ttd/journal"] = {200, state};
    Json::Value built = state;
    built["ok"] = true;
    built["frames_built"] = 30;
    built["frames_covered"] = 0;
    built["frames_refused"] = 0;
    built["records"] = 12345;
    built["cancelled"] = false;
    _caller->routes["POST /api/v1/emulator/emu-1/ttd/journal/build"] = {200, built};

    Json::Value on;
    on["action"] = "journal_on";
    mcp::ToolResult result = RunTool(*_registry, "time_travel", on, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_TRUE(_caller->Last("POST", "/api/v1/emulator/emu-1/ttd/journal")->body["enabled"].asBool());
    EXPECT_NE(result.text.find("frames 10..40"), std::string::npos) << result.text;

    Json::Value build;
    build["action"] = "journal_build";
    build["from_frame"] = 10;
    build["to_frame"] = 39;
    result = RunTool(*_registry, "time_travel", build, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    const FakeApiCaller::RecordedCall* call = _caller->Last("POST", "/api/v1/emulator/emu-1/ttd/journal/build");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["from_frame"].asUInt64(), 10u);
    EXPECT_EQ(call->body["to_frame"].asUInt64(), 39u);
    EXPECT_NE(result.text.find("30 frame(s), 12345 writes"), std::string::npos) << result.text;
}

TEST_F(McpTools_Test, TimeTravel_HistoryLimit_PostsLimitsAndSummarizes)
{
    Json::Value reply;
    reply["history_limit_frames"] = 0;
    reply["history_limit_bytes"] = 1073741824;
    reply["history_bytes"] = 524288000;
    reply["evicted_checkpoints"] = 120;
    reply["session_start_frame"] = 300;
    reply["current_end_frame"] = 900;
    reply["checkpoint_count"] = 601;
    reply["state"] = "recording";
    _caller->routes["POST /api/v1/emulator/emu-1/ttd/history-limit"] = {200, reply};

    Json::Value args;
    args["action"] = "history_limit";
    args["history_bytes"] = Json::UInt64(1073741824);
    mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    const FakeApiCaller::RecordedCall* call = _caller->Last("POST", "/api/v1/emulator/emu-1/ttd/history-limit");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["bytes"].asUInt64(), 1073741824u);
    EXPECT_FALSE(call->body.isMember("frames")) << "a missing limit is kept, not cleared";
    EXPECT_NE(result.text.find("1073741824 bytes"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("frames 300..900"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("120 oldest"), std::string::npos) << result.text;
}

TEST_F(McpTools_Test, TimeTravel_Start_PassesHistoryLimit)
{
    Json::Value reply;
    reply["started"] = true;
    reply["already_active"] = false;
    reply["state"] = "recording";
    reply["write_journal_enabled"] = true;
    _caller->routes["POST /api/v1/emulator/emu-1/ttd/start"] = {200, reply};

    Json::Value args;
    args["action"] = "start";
    args["history_frames"] = 3000;
    mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    const FakeApiCaller::RecordedCall* call = _caller->Last("POST", "/api/v1/emulator/emu-1/ttd/start");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["history_limit_frames"].asUInt64(), 3000u);
    EXPECT_FALSE(call->body.isMember("history_limit_bytes"));
}

TEST_F(McpTools_Test, TimeTravel_Start_JournalNotABoolean_RejectsBeforeAnyCall)
{
    Json::Value args;
    args["action"] = "start";
    args["journal"] = "development";
    mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);

    EXPECT_TRUE(result.isError);
    EXPECT_TRUE(_caller->calls.empty());
}

TEST_F(McpTools_Test, TimeTravel_StopInvalidatePositionMarkers_HitTheirRoutes)
{
    struct Case
    {
        const char* action;
        const char* method;
        const char* path;
    };
    const Case cases[] = {
        {"stop", "POST", "/api/v1/emulator/emu-1/ttd/stop"},
        {"invalidate", "POST", "/api/v1/emulator/emu-1/ttd/invalidate"},
        {"position", "GET", "/api/v1/emulator/emu-1/ttd/position"},
        {"markers", "GET", "/api/v1/emulator/emu-1/ttd/markers"},
        {"step_back_frame", "POST", "/api/v1/emulator/emu-1/ttd/step-back"},
        {"step_forward_frame", "POST", "/api/v1/emulator/emu-1/ttd/step-forward"},
    };
    for (const Case& c : cases)
    {
        _caller->calls.clear();
        Json::Value args;
        args["action"] = c.action;
        mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);

        EXPECT_FALSE(result.isError) << c.action << ": " << result.text;
        EXPECT_TRUE(_caller->Saw(c.method, c.path)) << c.action;
    }
}

TEST_F(McpTools_Test, TimeTravel_Seek_PostsFrameAndReportsBarrier)
{
    Json::Value reply;
    reply["reached"] = false;
    reply["arrived_at"]["frame"] = 40;
    reply["arrived_at"]["tinframe"] = 0;
    reply["halt_reason"] = "external_event";
    reply["blocking_marker"]["frame"] = 41;
    reply["blocking_marker"]["tinframe"] = 100;
    reply["blocking_marker"]["kind"] = "tape_control";
    reply["blocking_marker"]["reason"] = "play";
    _caller->routes["POST /api/v1/emulator/emu-1/ttd/seek"] = {200, reply};

    Json::Value args;
    args["action"] = "seek";
    args["frame"] = 50;
    args["tinframe"] = 1234;
    mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    const FakeApiCaller::RecordedCall* call = _caller->Last("POST", "/api/v1/emulator/emu-1/ttd/seek");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["frame"].asUInt(), 50u);
    EXPECT_EQ(call->body["tinframe"].asUInt(), 1234u);
    EXPECT_NE(result.text.find("Stopped at frame 40 (external_event)"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("tape_control 'play' at frame 41 t=100"), std::string::npos) << result.text;
}

TEST_F(McpTools_Test, TimeTravel_Seek_MissingFrame_RejectsBeforeAnyCall)
{
    Json::Value args;
    args["action"] = "seek";
    mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);

    EXPECT_TRUE(result.isError);
    EXPECT_NE(result.text.find("frame"), std::string::npos);
    EXPECT_TRUE(_caller->calls.empty());
}

TEST_F(McpTools_Test, TimeTravel_Seek_WhileRecording_ExplainsStopFirst)
{
    Json::Value conflict;
    conflict["error"] = "Conflict";
    conflict["message"] = "Cannot scrub while recording is active";
    conflict["state"] = "recording";
    _caller->routes["POST /api/v1/emulator/emu-1/ttd/seek"] = {409, conflict};

    Json::Value args;
    args["action"] = "seek";
    args["frame"] = 5;
    mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);

    EXPECT_TRUE(result.isError);
    EXPECT_NE(result.text.find("HTTP 409"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("action 'stop'"), std::string::npos) << result.text;
}

TEST_F(McpTools_Test, TimeTravel_StepInstruction_SendsDirection)
{
    Json::Value args;
    args["action"] = "step_back_instruction";
    mcp::ToolResult back = RunTool(*_registry, "time_travel", args, *_caller);
    ASSERT_FALSE(back.isError) << back.text;
    const FakeApiCaller::RecordedCall* call = _caller->Last("POST", "/api/v1/emulator/emu-1/ttd/step-instruction");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["dir"].asString(), "back");

    args["action"] = "step_forward_instruction";
    mcp::ToolResult forward = RunTool(*_registry, "time_travel", args, *_caller);
    ASSERT_FALSE(forward.isError) << forward.text;
    call = _caller->Last("POST", "/api/v1/emulator/emu-1/ttd/step-instruction");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["dir"].asString(), "forward");
}

TEST_F(McpTools_Test, TimeTravel_ReverseStep_NeedsExactlyOneUnit)
{
    Json::Value both;
    both["action"] = "reverse_step";
    both["count"] = 3;
    both["tstates"] = 100;
    EXPECT_TRUE(RunTool(*_registry, "time_travel", both, *_caller).isError);

    Json::Value neither;
    neither["action"] = "reverse_step";
    EXPECT_TRUE(RunTool(*_registry, "time_travel", neither, *_caller).isError);
    EXPECT_TRUE(_caller->calls.empty());

    Json::Value count;
    count["action"] = "reverse_step";
    count["count"] = 3;
    mcp::ToolResult result = RunTool(*_registry, "time_travel", count, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    const FakeApiCaller::RecordedCall* call = _caller->Last("POST", "/api/v1/emulator/emu-1/ttd/reverse-step");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["count"].asUInt(), 3u);
    EXPECT_FALSE(call->body.isMember("tstates"));
}

TEST_F(McpTools_Test, TimeTravel_ReverseStepOver_PostsTheVerbAndSaysWhatItDid)
{
    Json::Value reply;
    reply["stepped"] = true;
    reply["over_call"] = true;
    reply["skipped"] = 6;
    reply["pc"] = 0x8004;
    reply["frame"] = 12;
    reply["tinframe"] = 500;
    reply["text"] = "Stepped back over a routine (6 instructions) to #8004";
    _caller->routes["POST /api/v1/emulator/emu-1/ttd/reverse-step-over"] = {200, reply};

    Json::Value args;
    args["action"] = "reverse_step_over";
    const mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    ASSERT_NE(_caller->Last("POST", "/api/v1/emulator/emu-1/ttd/reverse-step-over"), nullptr);
    // An agent may read only the text: what happened and where
    EXPECT_NE(result.text.find("over a routine (6 instructions) to #8004"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("12"), std::string::npos) << result.text;
}

/// A card move's reply as the WebAPI answers it (TTDControl CardMove)
static Json::Value CardMoveReply(bool reached, const char* status, uint64_t from, uint64_t target)
{
    Json::Value reply;
    reply["cpu"] = "gs";
    reply["status"] = status;
    reply["reached"] = reached;
    reply["from"] = static_cast<Json::UInt64>(from);
    reply["target"] = static_cast<Json::UInt64>(target);
    if (!reached)
        reply["message"] = "card instruction 3 is before the history: it starts at card instruction 900";
    reply["card"]["cpu"] = "gs";
    reply["card"]["known"] = true;
    reply["card"]["instruction"] = static_cast<Json::UInt64>(reached ? target : from);
    reply["card"]["pc"] = 0x0A3C;
    reply["card"]["card_position"] = true;
    reply["card"]["caught_up"] = true;
    reply["card"]["main"]["frame"] = 12;
    reply["card"]["main"]["tinframe"] = 30411;
    reply["card"]["main"]["pc"] = 0x8009;
    reply["card"]["main"]["t_offset"] = 7;
    reply["card"]["main"]["inside"] = true;
    reply["frame"] = 12;
    reply["tinframe"] = 30411;
    return reply;
}

TEST_F(McpTools_Test, TimeTravel_CardSeek_PostsCpuAndInstructionAndSaysWhereBothCpusStand)
{
    _caller->routes["POST /api/v1/emulator/emu-1/ttd/seek"] = {200, CardMoveReply(true, "ok", 1000, 1205)};

    Json::Value missing;
    missing["action"] = "card_seek";
    missing["instruction"] = 1205;
    EXPECT_TRUE(RunTool(*_registry, "time_travel", missing, *_caller).isError) << "cpu is required";
    Json::Value noInstruction;
    noInstruction["action"] = "card_seek";
    noInstruction["cpu"] = "gs";
    EXPECT_TRUE(RunTool(*_registry, "time_travel", noInstruction, *_caller).isError);
    EXPECT_TRUE(_caller->calls.empty());

    Json::Value args;
    args["action"] = "card_seek";
    args["cpu"] = "gs";
    args["instruction"] = 1205;
    const mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    const FakeApiCaller::RecordedCall* call = _caller->Last("POST", "/api/v1/emulator/emu-1/ttd/seek");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["cpu"].asString(), "gs");
    EXPECT_EQ(call->body["instruction"].asUInt64(), 1205u);
    EXPECT_FALSE(call->body.isMember("frame"));
    // An agent may read only the text: the card's instruction and PC, the main CPU's boundary and offset
    EXPECT_NE(result.text.find("gs at card instruction 1205 (from 1000)"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("0x0A3C"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("0x8009"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("7 T into its next instruction"), std::string::npos) << result.text;
}

TEST_F(McpTools_Test, TimeTravel_CardStep_ANegativeCountStepsBack)
{
    _caller->routes["POST /api/v1/emulator/emu-1/ttd/step-instruction"] = {200, CardMoveReply(true, "ok", 1205, 1200)};
    Json::Value zero;
    zero["action"] = "card_step";
    zero["cpu"] = "gs";
    zero["count"] = 0;
    EXPECT_TRUE(RunTool(*_registry, "time_travel", zero, *_caller).isError);

    Json::Value args;
    args["action"] = "card_step";
    args["cpu"] = "neogs";
    args["count"] = -5;
    const mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    const FakeApiCaller::RecordedCall* call = _caller->Last("POST", "/api/v1/emulator/emu-1/ttd/step-instruction");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["cpu"].asString(), "neogs");
    EXPECT_EQ(call->body["dir"].asString(), "back");
    EXPECT_EQ(call->body["count"].asUInt64(), 5u);

    Json::Value one;
    one["action"] = "card_step";
    one["cpu"] = "gs";
    ASSERT_FALSE(RunTool(*_registry, "time_travel", one, *_caller).isError);
    call = _caller->Last("POST", "/api/v1/emulator/emu-1/ttd/step-instruction");
    EXPECT_EQ(call->body["dir"].asString(), "forward");
    EXPECT_EQ(call->body["count"].asUInt64(), 1u);
}

TEST_F(McpTools_Test, TimeTravel_CardReverseContinue_NoHitIsAnErrorTheModelReads)
{
    Json::Value reply = CardMoveReply(false, "no_hit", 1205, 0);
    reply["message"] = "no hit of cpu gs's breakpoints before card instruction 1205 in the history";
    reply["searched_frames"] = 7;
    reply["truncated"] = false;
    _caller->routes["POST /api/v1/emulator/emu-1/ttd/reverse-continue"] = {200, reply};

    Json::Value args;
    args["action"] = "card_reverse_continue";
    args["cpu"] = "gs";
    args["max_frames"] = 50;
    const mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);
    EXPECT_TRUE(result.isError);
    const FakeApiCaller::RecordedCall* call = _caller->Last("POST", "/api/v1/emulator/emu-1/ttd/reverse-continue");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["max_frames"].asUInt64(), 50u);
    EXPECT_FALSE(call->body.isMember("pcs"));
    EXPECT_NE(result.text.find("did not move (no_hit)"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("searched 7 frame(s)"), std::string::npos) << result.text;

    Json::Value hit = CardMoveReply(true, "ok", 1205, 1100);
    hit["breakpoint"]["id"] = 3;
    hit["breakpoint"]["kind"] = "execute";
    hit["breakpoint"]["address"] = 0x0A3C;
    hit["searched_frames"] = 1;
    hit["truncated"] = false;
    _caller->routes["POST /api/v1/emulator/emu-1/ttd/reverse-continue"] = {200, hit};
    const mcp::ToolResult found = RunTool(*_registry, "time_travel", args, *_caller);
    ASSERT_FALSE(found.isError) << found.text;
    EXPECT_NE(found.text.find("breakpoint 3 (execute 0x0A3C)"), std::string::npos) << found.text;
}

TEST_F(McpTools_Test, TimeTravel_CardReverseStepOver_GoesToTheReverseStepOverRouteWithTheCpu)
{
    Json::Value reply = CardMoveReply(true, "ok", 1205, 1190);
    reply["stepped"] = true;
    reply["over_call"] = true;
    reply["skipped"] = 14;
    _caller->routes["POST /api/v1/emulator/emu-1/ttd/reverse-step-over"] = {200, reply};

    Json::Value missing;
    missing["action"] = "card_reverse_step_over";
    EXPECT_TRUE(RunTool(*_registry, "time_travel", missing, *_caller).isError) << "cpu is required";

    Json::Value args;
    args["action"] = "card_reverse_step_over";
    args["cpu"] = "ms";
    const mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    const FakeApiCaller::RecordedCall* call = _caller->Last("POST", "/api/v1/emulator/emu-1/ttd/reverse-step-over");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["cpu"].asString(), "ms");
    EXPECT_NE(result.text.find("gs at card instruction 1190 (from 1205), stepped back over a routine of 14 instruction(s)"),
              std::string::npos)
        << result.text;

    // reverse_step_over with a card cpu: the same; without one (or main) the main CPU's, no cpu in the body
    Json::Value withCpu;
    withCpu["action"] = "reverse_step_over";
    withCpu["cpu"] = "gs";
    ASSERT_FALSE(RunTool(*_registry, "time_travel", withCpu, *_caller).isError);
    EXPECT_EQ(_caller->Last("POST", "/api/v1/emulator/emu-1/ttd/reverse-step-over")->body["cpu"].asString(), "gs");
    Json::Value main;
    main["action"] = "reverse_step_over";
    _caller->routes["POST /api/v1/emulator/emu-1/ttd/reverse-step-over"] = {200, Json::Value(Json::objectValue)};
    RunTool(*_registry, "time_travel", main, *_caller);
    EXPECT_FALSE(_caller->Last("POST", "/api/v1/emulator/emu-1/ttd/reverse-step-over")->body.isMember("cpu"));

    // Nothing moved (the history's start): an error the model reads
    Json::Value atStart = CardMoveReply(false, "at_start", 7, 6);
    atStart["message"] = "card instruction 6 is before the history";
    _caller->routes["POST /api/v1/emulator/emu-1/ttd/reverse-step-over"] = {200, atStart};
    const mcp::ToolResult refused = RunTool(*_registry, "time_travel", args, *_caller);
    EXPECT_TRUE(refused.isError);
    EXPECT_NE(refused.text.find("did not move (at_start)"), std::string::npos) << refused.text;
}

TEST_F(McpTools_Test, TimeTravel_CardStepOverAndOut_GoToStepInstructionWithTheKind)
{
    Json::Value reply = CardMoveReply(true, "ok", 1200, 1290);
    reply["kind"] = "over";
    reply["searched_frames"] = 1;
    reply["history_end"] = true;
    _caller->routes["POST /api/v1/emulator/emu-1/ttd/step-instruction"] = {200, reply};

    Json::Value missing;
    missing["action"] = "card_step_over";
    EXPECT_TRUE(RunTool(*_registry, "time_travel", missing, *_caller).isError) << "cpu is required";

    for (const char* action : {"card_step_over", "card_step_out"})
    {
        Json::Value args;
        args["action"] = action;
        args["cpu"] = "gs";
        const mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);
        ASSERT_FALSE(result.isError) << result.text;
        const FakeApiCaller::RecordedCall* call = _caller->Last("POST", "/api/v1/emulator/emu-1/ttd/step-instruction");
        ASSERT_NE(call, nullptr);
        EXPECT_EQ(call->body["cpu"].asString(), "gs");
        EXPECT_EQ(call->body["dir"].asString(), "forward");
        EXPECT_EQ(call->body["kind"].asString(), std::string(action) == "card_step_over" ? "over" : "out");
        EXPECT_FALSE(call->body.isMember("count"));
        EXPECT_NE(result.text.find("gs at card instruction 1290 (from 1200)"), std::string::npos) << result.text;
        EXPECT_NE(result.text.find("at its end (the next step runs on live)"), std::string::npos) << result.text;
    }

    // At the history's end: nothing moved, an error the model reads
    Json::Value atEnd = CardMoveReply(false, "at_end", 1290, 0);
    atEnd["message"] = "card instruction 1290 is the history's end: the next step runs on live";
    _caller->routes["POST /api/v1/emulator/emu-1/ttd/step-instruction"] = {200, atEnd};
    Json::Value args;
    args["action"] = "card_step_out";
    args["cpu"] = "neogs";
    const mcp::ToolResult refused = RunTool(*_registry, "time_travel", args, *_caller);
    EXPECT_TRUE(refused.isError);
    EXPECT_NE(refused.text.find("did not move (at_end)"), std::string::npos) << refused.text;
}

TEST_F(McpTools_Test, TimeTravel_CardRunToCursor_GoesToStepInstructionWithKindTo)
{
    Json::Value reply = CardMoveReply(true, "ok", 1200, 1214);
    reply["kind"] = "to";
    reply["cursor"] = 0x4020;
    reply["hit"] = true;
    reply["searched_frames"] = 1;
    _caller->routes["POST /api/v1/emulator/emu-1/ttd/step-instruction"] = {200, reply};

    Json::Value missing;
    missing["action"] = "card_run_to_cursor";
    missing["cpu"] = "gs";
    mcp::ToolResult result = RunTool(*_registry, "time_travel", missing, *_caller);
    EXPECT_TRUE(result.isError) << "addr is required";
    EXPECT_NE(result.text.find("requires 'addr'"), std::string::npos) << result.text;
    missing["addr"] = 70000;
    EXPECT_TRUE(RunTool(*_registry, "time_travel", missing, *_caller).isError) << "addr out of range";

    Json::Value args;
    args["action"] = "card_run_to_cursor";
    args["cpu"] = "neogs";
    args["addr"] = "0x4020";
    args["max_frames"] = 50;
    result = RunTool(*_registry, "time_travel", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    const FakeApiCaller::RecordedCall* call = _caller->Last("POST", "/api/v1/emulator/emu-1/ttd/step-instruction");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["cpu"].asString(), "neogs");
    EXPECT_EQ(call->body["dir"].asString(), "forward");
    EXPECT_EQ(call->body["kind"].asString(), "to");
    EXPECT_EQ(call->body["pc"].asUInt(), 0x4020u);
    EXPECT_EQ(call->body["max_frames"].asUInt(), 50u);
    EXPECT_NE(result.text.find("gs at card instruction 1214 (from 1200)"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("at the cursor 0x4020"), std::string::npos) << result.text;

    // Not reached: nothing moved, an error the model reads
    Json::Value miss = CardMoveReply(false, "no_hit", 1200, 0);
    miss["kind"] = "to";
    miss["cursor"] = 0x5000;
    miss["hit"] = false;
    miss["truncated"] = true;
    miss["message"] = "the card does not reach #5000 in the 50 frames searched (max_frames)";
    _caller->routes["POST /api/v1/emulator/emu-1/ttd/step-instruction"] = {200, miss};
    args["addr"] = "$5000";
    result = RunTool(*_registry, "time_travel", args, *_caller);
    EXPECT_TRUE(result.isError);
    EXPECT_NE(result.text.find("did not move (no_hit)"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("does not reach #5000"), std::string::npos) << result.text;
}

TEST_F(McpTools_Test, TimeTravel_CardPosition_ReadsThePositionsCards)
{
    Json::Value position;
    position["current"]["frame"] = 12;
    position["current"]["tinframe"] = 30411;
    position["state"] = "detached";
    position["cards"].append(CardMoveReply(true, "ok", 0, 1205)["card"]);
    _caller->routes["GET /api/v1/emulator/emu-1/ttd/position"] = {200, position};

    Json::Value args;
    args["action"] = "card_position";
    mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("Card gs: instruction 1205, PC 0x0A3C (card position"), std::string::npos) << result.text;

    args["cpu"] = "multisound";
    result = RunTool(*_registry, "time_travel", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("No card CPU 'multisound'"), std::string::npos) << result.text;
}

TEST_F(McpTools_Test, TimeTravel_ReverseContinue_ConvertsHexPcs)
{
    Json::Value reply;
    reply["matched"] = true;
    reply["pc"] = 0x8000;
    reply["frame"] = 12;
    reply["tinframe"] = 500;
    _caller->routes["POST /api/v1/emulator/emu-1/ttd/reverse-continue"] = {200, reply};

    Json::Value args;
    args["action"] = "reverse_continue";
    args["pcs"].append("0x8000");
    args["pcs"].append(4660);
    mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    const FakeApiCaller::RecordedCall* call = _caller->Last("POST", "/api/v1/emulator/emu-1/ttd/reverse-continue");
    ASSERT_NE(call, nullptr);
    ASSERT_EQ(call->body["pcs"].size(), 2u);
    EXPECT_EQ(call->body["pcs"][0].asUInt(), 0x8000u);
    EXPECT_EQ(call->body["pcs"][1].asUInt(), 4660u);
    EXPECT_NE(result.text.find("Hit PC"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("frame 12 t=500"), std::string::npos) << result.text;
}

TEST_F(McpTools_Test, TimeTravel_ReverseContinue_BadPc_RejectsBeforeAnyCall)
{
    Json::Value empty;
    empty["action"] = "reverse_continue";
    empty["pcs"] = Json::Value(Json::arrayValue);
    EXPECT_TRUE(RunTool(*_registry, "time_travel", empty, *_caller).isError);

    Json::Value junk;
    junk["action"] = "reverse_continue";
    junk["pcs"].append("start");
    EXPECT_TRUE(RunTool(*_registry, "time_travel", junk, *_caller).isError);
    EXPECT_TRUE(_caller->calls.empty());
}

TEST_F(McpTools_Test, TimeTravel_FindLast_ForwardsQueryAndReportsHit)
{
    Json::Value reply;
    reply["found"] = true;
    reply["frame"] = 7;
    reply["tinframe"] = 3000;
    reply["pc"] = 0xBF10;
    reply["value"] = 66;
    reply["phys_page"] = 5;
    reply["access"] = "write";
    _caller->routes["POST /api/v1/emulator/emu-1/ttd/find-last"] = {200, reply};

    Json::Value args;
    args["action"] = "find_last";
    args["addr"] = "0x5800";
    args["access"] = "write";
    args["phys_page"] = 5;
    args["before_frame"] = 20;
    mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    const FakeApiCaller::RecordedCall* call = _caller->Last("POST", "/api/v1/emulator/emu-1/ttd/find-last");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["addr"].asString(), "0x5800");  // the WebAPI parses hex strings itself
    EXPECT_EQ(call->body["access"].asString(), "write");
    EXPECT_EQ(call->body["phys_page"].asUInt(), 5u);
    EXPECT_EQ(call->body["before_frame"].asUInt(), 20u);
    EXPECT_NE(result.text.find("Last write at frame 7 t=3000 by PC"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("RAM page 5"), std::string::npos) << result.text;
}

/// space: find_last in the Sprinter's video / fast RAM - the space and the offset reach the WebAPI, the summary names
/// the offset found
TEST_F(McpTools_Test, TimeTravel_FindLast_ForwardsTheSpaceAndReportsTheOffset)
{
    Json::Value reply;
    reply["found"] = true;
    reply["frame"] = 3;
    reply["tinframe"] = 100;
    reply["pc"] = 0x800D;
    reply["value"] = 9;
    reply["phys_page"] = Json::Value();
    reply["access"] = "write";
    reply["space"] = "vram";
    reply["offset"] = 0x4805;
    _caller->routes["POST /api/v1/emulator/emu-1/ttd/find-last"] = {200, reply};

    Json::Value args;
    args["action"] = "find_last";
    args["addr"] = "0x4805";
    args["space"] = "vram";
    mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    const FakeApiCaller::RecordedCall* call = _caller->Last("POST", "/api/v1/emulator/emu-1/ttd/find-last");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["space"].asString(), "vram");
    EXPECT_EQ(call->body["addr"].asString(), "0x4805");
    EXPECT_NE(result.text.find("vram offset 18437"), std::string::npos) << result.text;
}

/// port_events: "when did the program ..." - the event, its argument and the
/// options reach POST /ttd/port-events (from_frame/to_frame as from/to), and
/// the summary lists each hit with its time, PC, port, value and AY register
TEST_F(McpTools_Test, TimeTravel_PortEvents_ForwardsTheQueryAndListsTheHits)
{
    Json::Value reply;
    reply["event"] = "ay-write";
    reply["direction"] = "out";
    reply["count"] = 1;
    reply["truncated"] = false;
    reply["scanned"] = 42;
    Json::Value hit;
    hit["index"] = 5;
    hit["frame"] = 120;
    hit["tinframe"] = 3500;
    hit["port"] = 0xBFFD;
    hit["value"] = 0x38;
    hit["pc"] = 0x800C;
    hit["ay_register"] = 7;
    reply["hits"].append(hit);
    _caller->routes["POST /api/v1/emulator/emu-1/ttd/port-events"] = {200, reply};

    Json::Value args;
    args["action"] = "port_events";
    args["event"] = "ay-write";
    args["event_arg"] = "7";
    args["from_frame"] = 100;
    args["limit"] = 10;
    args["newest"] = true;
    mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    const FakeApiCaller::RecordedCall* call = _caller->Last("POST", "/api/v1/emulator/emu-1/ttd/port-events");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["event"].asString(), "ay-write");
    EXPECT_EQ(call->body["arg"].asString(), "7");
    EXPECT_EQ(call->body["from"].asUInt(), 100u);
    EXPECT_EQ(call->body["limit"].asUInt(), 10u);
    EXPECT_TRUE(call->body["newest"].asBool());
    EXPECT_NE(result.text.find("1 hit(s) among 42 out record(s)"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("frame 120 t=3500"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("(R7)"), std::string::npos) << result.text;
}

TEST_F(McpTools_Test, TimeTravel_PortEvents_NeedsAnEvent)
{
    Json::Value args;
    args["action"] = "port_events";
    mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);
    ASSERT_TRUE(result.isError);
    EXPECT_NE(result.text.find("requires 'event'"), std::string::npos) << result.text;
    EXPECT_EQ(_caller->Last("POST", "/api/v1/emulator/emu-1/ttd/port-events"), nullptr);
}

TEST_F(McpTools_Test, TimeTravel_FindLast_BlockedReportsMarker)
{
    Json::Value reply;
    reply["found"] = false;
    reply["blocked"] = true;
    reply["marker_frame"] = 30;
    reply["marker_tinframe"] = 0;
    reply["marker_kind"] = "disk_write";
    reply["marker_reason"] = "Write Sector trk=1 sec=2 side=0";
    _caller->routes["POST /api/v1/emulator/emu-1/ttd/find-last"] = {200, reply};

    Json::Value args;
    args["action"] = "find_last";
    args["addr_from"] = 16384;
    args["addr_to"] = 23295;
    mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("replay barrier disk_write"), std::string::npos) << result.text;
}

/// TD-8: the summary names the part of history the search examined
TEST_F(McpTools_Test, TimeTravel_FindLast_ReportsTheSearchWindow)
{
    Json::Value reply;
    reply["found"] = false;
    reply["blocked"] = true;
    reply["marker_frame"] = 30;
    reply["marker_tinframe"] = 1200;
    reply["marker_kind"] = "disk_write";
    reply["marker_reason"] = "Write Sector";
    reply["covered_from"] = 30;
    reply["covered_from_tinframe"] = 1200;
    reply["covered_to"] = 90;
    reply["covered_to_tinframe"] = 0;
    _caller->routes["POST /api/v1/emulator/emu-1/ttd/find-last"] = {200, reply};

    Json::Value args;
    args["action"] = "find_last";
    args["addr"] = 23296;
    mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("Searched frame 30 t=1200 .. frame 90."), std::string::npos) << result.text;
}

TEST_F(McpTools_Test, TimeTravel_ReverseContinue_NoMatchReportsTheSearchWindowNotFrameZero)
{
    Json::Value reply;
    reply["matched"] = false;
    reply["pc"] = 65535;
    reply["frame"] = 0;
    reply["tinframe"] = 0;
    reply["covered_from"] = 1;
    reply["covered_from_tinframe"] = 0;
    reply["covered_to"] = 40;
    reply["covered_to_tinframe"] = 500;
    _caller->routes["POST /api/v1/emulator/emu-1/ttd/reverse-continue"] = {200, reply};

    Json::Value args;
    args["action"] = "reverse_continue";
    args["pcs"].append(0x8100);
    mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_EQ(result.text.find("stopped at frame 0"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("No PC match. Searched frame 1 .. frame 40 t=500."), std::string::npos) << result.text;
}

TEST_F(McpTools_Test, TimeTravel_FindLast_NoCriterion_RejectsBeforeAnyCall)
{
    Json::Value args;
    args["action"] = "find_last";
    args["access"] = "write";
    mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);

    EXPECT_TRUE(result.isError);
    EXPECT_TRUE(_caller->calls.empty());
}

TEST_F(McpTools_Test, TimeTravel_Resume_PostsOptionalStartPoint)
{
    Json::Value args;
    args["action"] = "resume";
    mcp::ToolResult here = RunTool(*_registry, "time_travel", args, *_caller);
    ASSERT_FALSE(here.isError) << here.text;
    const FakeApiCaller::RecordedCall* call = _caller->Last("POST", "/api/v1/emulator/emu-1/ttd/resume");
    ASSERT_NE(call, nullptr);
    EXPECT_FALSE(call->body.isMember("frame"));  // resume from the current position

    args["frame"] = 25;
    mcp::ToolResult there = RunTool(*_registry, "time_travel", args, *_caller);
    ASSERT_FALSE(there.isError) << there.text;
    call = _caller->Last("POST", "/api/v1/emulator/emu-1/ttd/resume");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["frame"].asUInt(), 25u);
}

TEST_F(McpTools_Test, TimeTravel_DumpAndLoad_PostPath)
{
    Json::Value dumped;
    dumped["ok"] = true;
    dumped["path"] = "/tmp/s.ttd";
    dumped["bytes"] = 4096;
    _caller->routes["POST /api/v1/emulator/emu-1/ttd/dump"] = {200, dumped};

    Json::Value args;
    args["action"] = "dump";
    args["path"] = "/tmp/s.ttd";
    mcp::ToolResult dump = RunTool(*_registry, "time_travel", args, *_caller);
    ASSERT_FALSE(dump.isError) << dump.text;
    EXPECT_NE(dump.text.find("4096 bytes"), std::string::npos) << dump.text;

    args["action"] = "load";
    mcp::ToolResult load = RunTool(*_registry, "time_travel", args, *_caller);
    ASSERT_FALSE(load.isError) << load.text;
    const FakeApiCaller::RecordedCall* call = _caller->Last("POST", "/api/v1/emulator/emu-1/ttd/load");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["path"].asString(), "/tmp/s.ttd");
}

TEST_F(McpTools_Test, TimeTravel_ExportClip_PostsTheRangeAndDirectory)
{
    Json::Value written;
    written["ok"] = true;
    written["path"] = "/tmp/clip";
    written["frames"] = 301;
    written["bytes"] = 123456;
    written["planeb"] = false;
    written["width"] = 352;
    written["height"] = 288;
    written["seconds"] = 0.5;
    _caller->routes["POST /api/v1/emulator/emu-1/ttd/export-clip"] = {200, written};

    Json::Value args;
    args["action"] = "export_clip";
    args["from_frame"] = 100;
    args["to_frame"] = 400;
    args["path"] = "/tmp/clip";
    args["chunk"] = 250;
    mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("301 frame(s), 352x288"), std::string::npos) << result.text;
    const FakeApiCaller::RecordedCall* call = _caller->Last("POST", "/api/v1/emulator/emu-1/ttd/export-clip");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["from"].asUInt64(), 100u);
    EXPECT_EQ(call->body["to"].asUInt64(), 400u);
    EXPECT_EQ(call->body["path"].asString(), "/tmp/clip");
    EXPECT_EQ(call->body["chunk"].asUInt(), 250u);
}

TEST_F(McpTools_Test, TimeTravel_ExportClip_NeedsRangeAndPath)
{
    Json::Value args;
    args["action"] = "export_clip";
    args["from_frame"] = 100;
    args["path"] = "/tmp/clip";
    mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);
    EXPECT_TRUE(result.isError);
    EXPECT_NE(result.text.find("requires 'from_frame', 'to_frame' and 'path'"), std::string::npos) << result.text;
    EXPECT_EQ(_caller->Last("POST", "/api/v1/emulator/emu-1/ttd/export-clip"), nullptr);
}

TEST_F(McpTools_Test, TimeTravel_FileInfo_GetsWithoutATargetAndSummarizesTheMachine)
{
    Json::Value info;
    info["ok"] = true;
    info["path"] = "/tmp/s.ttd";
    info["file_bytes"] = 8192;
    info["session_start_frame"] = 25;
    info["session_end_frame"] = 16595;
    info["checkpoint_count"] = 16571;
    info["recorded_by"] = "emu-7";
    info["machine"]["model"] = "PENTAGON";
    info["machine"]["model_id"] = 1;
    info["machine"]["general_sound"] = "z80";
    info["machine"]["turbo_sound"] = "turbosound";
    info["machine"]["peripherals"].append("betadisk");
    info["machine"]["peripherals"].append("gs");
    _caller->routes["GET /api/v1/ttd/file-info?path=%2Ftmp%2Fs.ttd"] = {200, info};

    Json::Value args;
    args["action"] = "file_info";
    args["path"] = "/tmp/s.ttd";
    mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    // A file, not a session: the only call is the file-info GET (no target resolution)
    ASSERT_EQ(_caller->calls.size(), 1u);
    EXPECT_EQ(_caller->calls[0].path, "/api/v1/ttd/file-info?path=%2Ftmp%2Fs.ttd");
    EXPECT_NE(result.text.find("on PENTAGON, General Sound z80, TurboSound turbosound"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("frames 25..16595"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("devices: betadisk gs"), std::string::npos) << result.text;
    EXPECT_EQ(result.structured["machine"]["general_sound"].asString(), "z80");
}

TEST_F(McpTools_Test, TimeTravel_FileInfo_WithoutPathOrUnreadable)
{
    Json::Value args;
    args["action"] = "file_info";
    mcp::ToolResult missing = RunTool(*_registry, "time_travel", args, *_caller);
    EXPECT_TRUE(missing.isError);
    EXPECT_TRUE(_caller->calls.empty());

    Json::Value refused;
    refused["ok"] = false;
    refused["path"] = "/tmp/x.bin";
    refused["error"] = "not a .ttd file (bad magic)";
    _caller->routes["GET /api/v1/ttd/file-info?path=%2Ftmp%2Fx.bin"] = {400, refused};
    args["path"] = "/tmp/x.bin";
    mcp::ToolResult bad = RunTool(*_registry, "time_travel", args, *_caller);
    EXPECT_TRUE(bad.isError);
    EXPECT_NE(bad.text.find("bad magic"), std::string::npos) << bad.text;
}

TEST_F(McpTools_Test, TimeTravel_Status_NamesTheRecordedMachine)
{
    Json::Value status;
    status["ttd_available"] = true;
    status["state"] = "detached";
    status["session_start_frame"] = 25;
    status["current_end_frame"] = 99;
    status["checkpoint_count"] = 75;
    status["machine"]["model"] = "ATM710";
    status["machine"]["model_id"] = 9;
    status["machine"]["general_sound"] = "ngs";
    status["machine"]["turbo_sound"] = "none";
    _caller->routes["GET /api/v1/emulator/emu-1/ttd/status"] = {200, status};

    Json::Value args;
    args["action"] = "status";
    mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("recorded on ATM710, General Sound ngs"), std::string::npos) << result.text;
}

TEST_F(McpTools_Test, TimeTravel_DumpFailure_IsError)
{
    // The dump route answers 200 with ok:false when serialization fails
    Json::Value failed;
    failed["ok"] = false;
    failed["error"] = "no session";
    _caller->routes["POST /api/v1/emulator/emu-1/ttd/dump"] = {200, failed};

    Json::Value args;
    args["action"] = "dump";
    args["path"] = "/tmp/s.ttd";
    mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);

    EXPECT_TRUE(result.isError);
    EXPECT_NE(result.text.find("no session"), std::string::npos) << result.text;
}

/// F3: a refused dump's text names the real reason and the status (an agent sees only the text)
TEST_F(McpTools_Test, TimeTravel_DumpRefused_TextNamesTheReason)
{
    for (const auto& [status, message] :
         {std::pair<int, std::string>{409, "Cannot open file: /ro/s.ttd (/ro/s.ttd.partial: cannot create: Permission denied)"},
          std::pair<int, std::string>{507, "writing the index failed: No space left on device (the partial file "
                                           "/tmp/s.ttd.partial was removed)"}})
    {
        Json::Value failed;
        failed["ok"] = false;
        failed["error"] = status == 507 ? "Insufficient Storage" : "Conflict";
        failed["message"] = message;
        failed["reason"] = status == 507 ? "no_space" : "io";
        failed["partial_removed"] = status == 507;
        _caller->routes["POST /api/v1/emulator/emu-1/ttd/dump"] = {status, failed};

        Json::Value args;
        args["action"] = "dump";
        args["path"] = "/tmp/s.ttd";
        mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);

        EXPECT_TRUE(result.isError);
        EXPECT_NE(result.text.find(std::to_string(status)), std::string::npos) << result.text;
        EXPECT_NE(result.text.find(status == 507 ? "No space left on device" : "Permission denied"), std::string::npos)
            << result.text;
    }
}

TEST_F(McpTools_Test, TimeTravel_DumpWithoutPath_RejectsBeforeAnyCall)
{
    Json::Value args;
    args["action"] = "dump";
    mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);

    EXPECT_TRUE(result.isError);
    EXPECT_TRUE(_caller->calls.empty());
}

TEST_F(McpTools_Test, InspectState_TtdAspect_FetchesStatusAndPosition)
{
    Json::Value status;
    status["ttd_available"] = true;
    status["state"] = "detached";
    status["session_start_frame"] = 0;
    status["current_end_frame"] = 120;
    status["checkpoint_count"] = 121;
    _caller->routes["GET /api/v1/emulator/emu-1/ttd/status"] = {200, status};
    Json::Value position;
    position["current"]["frame"] = 42;
    position["current"]["tinframe"] = 0;
    position["session_end"]["frame"] = 120;
    position["session_end"]["tinframe"] = 0;
    position["state"] = "detached";
    _caller->routes["GET /api/v1/emulator/emu-1/ttd/position"] = {200, position};

    Json::Value args;
    args["aspects"].append("ttd");
    mcp::ToolResult result = RunTool(*_registry, "inspect_state", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    ASSERT_TRUE(result.structured.isMember("ttd"));
    EXPECT_EQ(result.structured["ttd"]["checkpoint_count"].asUInt(), 121u);
    EXPECT_EQ(result.structured["ttd"]["position"]["current"]["frame"].asUInt(), 42u);
    EXPECT_NE(result.text.find("[ttd] detached, frames 0..120, 121 checkpoint(s), at frame 42"), std::string::npos)
        << result.text;
}

TEST_F(McpTools_Test, InspectState_TtdAspect_EngineMissing_SkipsPosition)
{
    Json::Value status;
    status["ttd_available"] = false;
    status["state"] = "idle";
    _caller->routes["GET /api/v1/emulator/emu-1/ttd/status"] = {200, status};

    Json::Value args;
    args["aspects"].append("ttd");
    mcp::ToolResult result = RunTool(*_registry, "inspect_state", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_FALSE(_caller->Saw("GET", "/api/v1/emulator/emu-1/ttd/position"));
    EXPECT_NE(result.text.find("not available"), std::string::npos) << result.text;
}

TEST_F(McpTools_Test, TimeTravel_UnknownAction_Errors)
{
    Json::Value args;
    args["action"] = "rewind";
    mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);

    EXPECT_TRUE(result.isError);
    EXPECT_NE(result.text.find("Unknown action 'rewind'."), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("Valid actions: status, start, stop"), std::string::npos) << result.text;
    EXPECT_EQ(result.text.find("Did you mean"), std::string::npos) << "nothing is close to 'rewind': " << result.text;
}

// An unknown action answers with the nearest valid one and the whole list (E1): the list is the schema enum's
TEST_F(McpTools_Test, EmulatorManage_UnknownAction_ListsValidOnesAndSuggestsTheNearest)
{
    Json::Value args;
    args["action"] = "slots_plugg";
    mcp::ToolResult result = RunTool(*_registry, "emulator_manage", args, *_caller);

    ASSERT_TRUE(result.isError);
    EXPECT_NE(result.text.find("Unknown action 'slots_plugg'. Did you mean 'slots_plug'?"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("Valid actions: create, switch_model, list"), std::string::npos) << result.text;

    const mcp::ToolDefinition* tool = _registry->Find("emulator_manage");
    ASSERT_NE(tool, nullptr);
    const Json::Value& offered = tool->inputSchema["properties"]["action"]["enum"];
    ASSERT_TRUE(offered.isArray());
    ASSERT_GT(offered.size(), 0u);
    for (const Json::Value& action : offered)
        EXPECT_NE(result.text.find(action.asString()), std::string::npos) << "the answer lists " << action.asString();
}

// 'slots_unplug' is 'slots_remove' under the name agents asked for (E1)
TEST_F(McpTools_Test, EmulatorManage_SlotsUnplug_IsAnAliasOfSlotsRemove)
{
    Json::Value args;
    args["action"] = "slots_unplug";
    mcp::ToolResult noSlot = RunTool(*_registry, "emulator_manage", args, *_caller);
    EXPECT_TRUE(noSlot.isError) << "unplug needs a slot, as remove does";
    EXPECT_NE(noSlot.text.find("requires 'slot'"), std::string::npos) << noSlot.text;

    args["slot"] = "zxbus.1";
    args["dry_run"] = true;
    RunTool(*_registry, "emulator_manage", args, *_caller);
    const auto* remove = _caller->Last("POST", "/api/v1/emulator/emu-1/slots/zxbus.1/remove");
    ASSERT_NE(remove, nullptr);
    EXPECT_TRUE(remove->body["dryRun"].asBool());

    const mcp::ToolDefinition* tool = _registry->Find("emulator_manage");
    ASSERT_NE(tool, nullptr);
    bool offered = false;
    for (const Json::Value& action : tool->inputSchema["properties"]["action"]["enum"])
        offered = offered || action.asString() == "slots_unplug";
    EXPECT_TRUE(offered) << "the schema offers the alias";
}

// The flame graph exports are in the format enum: a client that checks arguments against the schema sends them
TEST_F(McpTools_Test, AnalyzePerformance_FormatEnumOffersTheFlameGraphExports)
{
    const mcp::ToolDefinition* tool = _registry->Find("analyze_performance");
    ASSERT_NE(tool, nullptr);
    std::set<std::string> offered;
    for (const Json::Value& format : tool->inputSchema["properties"]["format"]["enum"])
        offered.insert(format.asString());
    for (const char* format : {"kit", "json", "entries", "sym", "ann", "folded", "speedscope", "skoolkit-map"})
        EXPECT_TRUE(offered.count(format)) << format;
}

// A read whose MCP text was a headline only now carries the data: agents get the text alone (found in the field trials:
// coverage_read and audio_status answered "Coverage report [target ...]" and nothing else)
TEST_F(McpTools_Test, ReadsAnswerTheirDataInTheText)
{
    Json::Value coverage;
    coverage["executed_count"] = 9;
    coverage["coverage_percent"] = 0.0137;
    coverage["instructions"] = 120;
    coverage["range_count"] = 3;
    coverage["recording"] = true;
    for (const auto& [start, end] : std::vector<std::pair<const char*, const char*>>{{"0x5F9B", "0x5FA0"}, {"0x5FA2", "0x5FA4"}})
    {
        Json::Value range;
        range["start"] = start;
        range["end"] = end;
        coverage["ranges"].append(range);
    }
    _caller->routes["GET /api/v1/emulator/emu-1/coverage?max_ranges=2"] = {200, coverage};
    Json::Value args;
    args["action"] = "coverage_read";
    args["max_ranges"] = 2;
    mcp::ToolResult result = RunTool(*_registry, "analyze_performance", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("9 address(es) executed (0.01 %), 120 instruction(s), 3 range(s), recording:\n"
                               "$5F9B-$5FA0 $5FA2-$5FA4\n(the first 2; max_ranges=0 lists all)"),
              std::string::npos)
        << result.text;

    Json::Value status;
    status["active"] = false;
    status["file_closed"] = true;
    status["wav_path"] = "/tmp/a.wav";
    _caller->routes["GET /api/v1/emulator/emu-1/audio/capture/status"] = {200, status};
    Json::Value media;
    media["action"] = "audio_status";
    result = RunTool(*_registry, "capture_media", media, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("file_closed=true"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("wav_path=/tmp/a.wav"), std::string::npos) << result.text;

    Json::Value withText;
    withText["count"] = 2;
    withText["text"] = "2 tables found";
    _caller->routes["GET /api/v1/emulator/emu-1/symbols/scan"] = {200, withText};
    Json::Value scan;
    scan["action"] = "scan";
    result = RunTool(*_registry, "manage_symbols", scan, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("\n2 tables found"), std::string::npos) << "the route's own text first: " << result.text;
    EXPECT_EQ(result.text.find("count="), std::string::npos) << result.text;
}

// The plan tool's description is the agent's only reference: it names every operation the parser takes and the
// features plans gained later (expect_screen similar, irq:<field> metrics, the start snapshot, the plan's invariants)
TEST_F(McpTools_Test, Plan_DescriptionNamesEveryOperationAndMetric)
{
    const mcp::ToolDefinition* tool = _registry->Find("plan");
    ASSERT_NE(tool, nullptr);
    const std::string text = tool->inputSchema["properties"]["plan"]["description"].asString();
    for (int op = 0;; ++op)
    {
        const std::string name = plan::OpName(static_cast<plan::Op>(op));
        if (name == "?")
            break;
        const bool named = text.find(name + " ") != std::string::npos || text.find(name + ",") != std::string::npos;
        EXPECT_TRUE(named) << name;
    }
    for (const char* feature : {"similar", "min_ssim", "irq:<", "missed_di", "span:<", "start?", "invariants?"})
        EXPECT_NE(text.find(feature), std::string::npos) << feature;
}

// ===========================================================================
// TargetResolver
// ===========================================================================

TEST_F(McpTools_Test, TargetResolver_SingleInstance_ResolvesToIt)
{
    struct Outcome
    {
        bool ok = false;
        std::string id;
    } outcome;

    mcp::TargetResolver::Resolve("auto", *_caller, [&outcome](bool ok, const std::string& idOrError) {
        outcome.ok = ok;
        outcome.id = idOrError;
    });

    EXPECT_TRUE(outcome.ok);
    EXPECT_EQ(outcome.id, "emu-1");
}

TEST_F(McpTools_Test, TargetResolver_ZeroInstances_AutoCreatesDefault)
{
    _caller->routes["GET /api/v1/emulator"] = {200, EmulatorList({})};
    Json::Value created;
    created["id"] = "emu-auto";
    _caller->routes["POST /api/v1/emulator/start"] = {201, created};

    bool ok = false;
    std::string id;
    mcp::TargetResolver::Resolve("auto", *_caller, [&](bool resolved, const std::string& idOrError) {
        ok = resolved;
        id = idOrError;
    });

    EXPECT_TRUE(ok);
    EXPECT_EQ(id, "emu-auto");
    const FakeApiCaller::RecordedCall* call = _caller->Last("POST", "/api/v1/emulator/start");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["model"].asString(), mcp::TargetResolver::kDefaultAutoCreateModel);
}

TEST_F(McpTools_Test, TargetResolver_MultipleInstances_RefusesWithCandidateList)
{
    _caller->routes["GET /api/v1/emulator"] = {200, EmulatorList({"emu-a", "emu-b"})};

    bool ok = true;
    std::string error;
    mcp::TargetResolver::Resolve("auto", *_caller, [&](bool resolved, const std::string& idOrError) {
        ok = resolved;
        error = idOrError;
    });

    EXPECT_FALSE(ok);
    EXPECT_NE(error.find("emu-a, emu-b"), std::string::npos);
}

TEST_F(McpTools_Test, TargetResolver_ExplicitId_ValidatedAgainstInstance)
{
    _caller->routes["GET /api/v1/emulator/emu-1"] = {200, Json::Value(Json::objectValue)};

    bool ok = false;
    std::string id;
    mcp::TargetResolver::Resolve("emu-1", *_caller, [&](bool resolved, const std::string& idOrError) {
        ok = resolved;
        id = idOrError;
    });

    EXPECT_TRUE(ok);
    EXPECT_EQ(id, "emu-1");
}

// PLAN #42: the video_layout and video_text aspects hit /video/layout and /video/text
// and summarize the layer windows / the text rows
TEST_F(McpTools_Test, InspectState_VideoAspects_FetchLayoutAndText)
{
    Json::Value layer;
    layer["id"] = "atm16";
    layer["surface"]["width"] = 320;
    layer["surface"]["height"] = 200;
    layer["window"]["first_line"] = 68;
    layer["window"]["line_count"] = 200;
    layer["window"]["first_t"] = 8;
    layer["window"]["t_count"] = 160;
    layer["window"]["dots_per_t"] = 2;
    Json::Value layout;
    layout["available"] = true;
    layout["mapped"] = true;
    layout["family"] = "atm";
    layout["video_mode"] = "ATM16";
    layout["layers"].append(layer);
    _caller->routes["GET /api/v1/emulator/emu-1/video/layout"] = {200, layout};

    Json::Value line;
    line["text"] = "HELLO....";
    Json::Value text;
    text["available"] = true;
    text["layer"] = "atmtx";
    text["columns"] = 80;
    text["rows"] = 25;
    text["lines"].append(line);
    _caller->routes["GET /api/v1/emulator/emu-1/video/text"] = {200, text};

    Json::Value args;
    Json::Value aspects(Json::arrayValue);
    aspects.append("video_layout");
    aspects.append("video_text");
    args["aspects"] = aspects;
    mcp::ToolResult result = RunTool(*_registry, "inspect_state", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_TRUE(_caller->Saw("GET", "/api/v1/emulator/emu-1/video/layout"));
    EXPECT_TRUE(_caller->Saw("GET", "/api/v1/emulator/emu-1/video/text"));
    EXPECT_EQ(result.structured["video_layout"]["family"].asString(), "atm");
    EXPECT_NE(result.text.find("[video_layout] ATM16, family atm"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("atm16 320x200, lines 68+200, T 8+160 at 2 dots/T"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("[video_text] atmtx 80x25"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("\n  HELLO"), std::string::npos) << result.text;
}

// transfer_state: the resolved target is the source; 'to' or 'model' picks the destination
TEST_F(McpTools_Test, EmulatorManage_TransferState_PostsToOrModel)
{
    Json::Value report;
    report["ok"] = true;
    report["target_id"] = "emu-2";
    report["summary"] = "clone: 12 copied";
    _caller->routes["POST /api/v1/emulator/emu-1/snapshot/transfer"] = {200, report};

    Json::Value args;
    args["action"] = "transfer_state";
    args["to"] = "emu-2";
    args["check"] = true;
    mcp::ToolResult result = RunTool(*_registry, "emulator_manage", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    const auto* call = _caller->Last("POST", "/api/v1/emulator/emu-1/snapshot/transfer");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["to"].asString(), "emu-2");
    EXPECT_TRUE(call->body["check"].asBool());
    EXPECT_FALSE(call->body.isMember("model"));
    EXPECT_NE(result.text.find("12 copied"), std::string::npos) << result.text;

    Json::Value create;
    create["action"] = "transfer_state";
    create["model"] = "PENTAGON";
    create["ram_size"] = 512;
    RunTool(*_registry, "emulator_manage", create, *_caller);
    const auto* call2 = _caller->Last("POST", "/api/v1/emulator/emu-1/snapshot/transfer");
    ASSERT_NE(call2, nullptr);
    EXPECT_EQ(call2->body["model"].asString(), "PENTAGON");
    EXPECT_EQ(call2->body["ram_size"].asUInt(), 512u);
    EXPECT_FALSE(call2->body.isMember("to"));
    EXPECT_FALSE(call2->body.isMember("start")) << "omitted: the route's default";

    // The route's other options, as every surface has them (W0b parity)
    create["symbolic_id"] = "fork";
    create["start"] = false;
    create["keep_frame_position"] = false;
    RunTool(*_registry, "emulator_manage", create, *_caller);
    const auto* call3 = _caller->Last("POST", "/api/v1/emulator/emu-1/snapshot/transfer");
    ASSERT_NE(call3, nullptr);
    EXPECT_EQ(call3->body["symbolic_id"].asString(), "fork");
    EXPECT_FALSE(call3->body["start"].asBool());
    ASSERT_TRUE(call3->body.isMember("keep_frame_position"));
    EXPECT_FALSE(call3->body["keep_frame_position"].asBool());
}

TEST_F(McpTools_Test, EmulatorManage_TransferState_NeedsExactlyOneDestination)
{
    Json::Value args;
    args["action"] = "transfer_state";
    EXPECT_TRUE(RunTool(*_registry, "emulator_manage", args, *_caller).isError);

    args["to"] = "emu-2";
    args["model"] = "48K";
    EXPECT_TRUE(RunTool(*_registry, "emulator_manage", args, *_caller).isError);
    EXPECT_FALSE(_caller->Saw("POST", "/api/v1/emulator/emu-1/snapshot/transfer"));
}

// A refusal (422) surfaces the report's per-item reasons, not just the status
TEST_F(McpTools_Test, EmulatorManage_TransferState_RefusalSurfacesReport)
{
    Json::Value report;
    report["ok"] = false;
    report["reason"] = "the target lacks RAM page 9";
    report["summary"] = "refused: the target lacks RAM page 9";
    _caller->routes["POST /api/v1/emulator/emu-1/snapshot/transfer"] = {422, report};

    Json::Value args;
    args["action"] = "transfer_state";
    args["to"] = "emu-2";
    mcp::ToolResult result = RunTool(*_registry, "emulator_manage", args, *_caller);
    EXPECT_TRUE(result.isError);
    EXPECT_NE(result.text.find("page 9"), std::string::npos) << result.text;
}

// ===========================================================================
// rzx_playback
// ===========================================================================

TEST_F(McpTools_Test, RzxPlayback_Play_PostsPathAndOptions)
{
    Json::Value args;
    args["action"] = "play";
    args["path"] = "/nonexistent/eric.rzx";
    args["desync_mode"] = "tolerant";
    args["switch_model"] = false;
    mcp::ToolResult result = RunTool(*_registry, "rzx_playback", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    const FakeApiCaller::RecordedCall* call = _caller->Last("POST", "/api/v1/emulator/emu-1/rzx/play");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["path"].asString(), "/nonexistent/eric.rzx");
    EXPECT_EQ(call->body["desync_mode"].asString(), "tolerant");
    EXPECT_FALSE(call->body["switch_model"].asBool());
    EXPECT_FALSE(call->body.isMember("ld_air_parity_quirk"));
}

TEST_F(McpTools_Test, RzxPlayback_Status_ReportsTheSummary)
{
    Json::Value status;
    status["loaded"] = true;
    status["summary"] = "playing frame 1200 / 32315 (3.7%), block 1 / 1, 0 desyncs";
    _caller->routes["GET /api/v1/emulator/emu-1/rzx/status"] = {200, status};

    Json::Value args;
    args["action"] = "status";
    mcp::ToolResult result = RunTool(*_registry, "rzx_playback", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("frame 1200 / 32315"), std::string::npos) << result.text;
}

TEST_F(McpTools_Test, RzxPlayback_StopAndBadInput)
{
    Json::Value stop;
    stop["action"] = "stop";
    EXPECT_FALSE(RunTool(*_registry, "rzx_playback", stop, *_caller).isError);
    EXPECT_TRUE(_caller->Saw("POST", "/api/v1/emulator/emu-1/rzx/stop"));

    _caller->calls.clear();
    Json::Value noPath;
    noPath["action"] = "play";
    EXPECT_TRUE(RunTool(*_registry, "rzx_playback", noPath, *_caller).isError);
    Json::Value badMode;
    badMode["action"] = "play";
    badMode["path"] = "x.rzx";
    badMode["desync_mode"] = "loose";
    EXPECT_TRUE(RunTool(*_registry, "rzx_playback", badMode, *_caller).isError);
    EXPECT_TRUE(_caller->calls.empty()) << "rejected before any HTTP traffic";
}

TEST_F(McpTools_Test, RzxPlayback_RecordPostsThePathAndStopSaysWhatWasWritten)
{
    Json::Value started;
    started["status"] = "success";
    started["message"] = "Recording RZX to /runs/a.rzx; rzx/stop writes it";
    _caller->routes["POST /api/v1/emulator/emu-1/rzx/record"] = {200, started};
    Json::Value written;
    written["status"] = "success";
    written["message"] = "RZX recording: 120 frames written to /runs/a.rzx (stopped)";
    _caller->routes["POST /api/v1/emulator/emu-1/rzx/stop"] = {200, written};

    Json::Value noPath;
    noPath["action"] = "record";
    EXPECT_TRUE(RunTool(*_registry, "rzx_playback", noPath, *_caller).isError);
    EXPECT_TRUE(_caller->calls.empty()) << "rejected before any HTTP traffic";

    Json::Value record;
    record["action"] = "record";
    record["path"] = "/runs/a.rzx";
    mcp::ToolResult result = RunTool(*_registry, "rzx_playback", record, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("Recording RZX to /runs/a.rzx"), std::string::npos) << result.text;
    EXPECT_TRUE(_caller->Saw("POST", "/api/v1/emulator/emu-1/rzx/record"));

    Json::Value stop;
    stop["action"] = "stop";
    result = RunTool(*_registry, "rzx_playback", stop, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("120 frames written"), std::string::npos) << "the text carries the news: " << result.text;
}

TEST_F(McpTools_Test, RzxPlayback_Seek_PostsFrame)
{
    Json::Value args;
    args["action"] = "seek";
    args["frame"] = 1200;
    ASSERT_FALSE(RunTool(*_registry, "rzx_playback", args, *_caller).isError);
    const FakeApiCaller::RecordedCall* call = _caller->Last("POST", "/api/v1/emulator/emu-1/rzx/seek");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["frame"].asInt(), 1200);

    _caller->calls.clear();
    Json::Value noFrame;
    noFrame["action"] = "seek";
    EXPECT_TRUE(RunTool(*_registry, "rzx_playback", noFrame, *_caller).isError);
    EXPECT_TRUE(_caller->calls.empty());
}

/// memory_access: every memory by name. Regions go to /memory/region/{name} (list, read, write, save, load), the Z80
/// view to /memory/read and /memory/write (hex turned into data bytes); bad requests never reach the WebAPI
TEST_F(McpTools_Test, MemoryAccess_ReachesRegionsAndTheZ80View)
{
    Json::Value list;
    Json::Value vram;
    vram["name"] = "sprinter.vram";
    vram["aliases"].append("vram");
    vram["size_hex"] = "0x40000";
    vram["writable"] = true;
    Json::Value flash;
    flash["name"] = "neogs.flash";
    flash["aliases"] = Json::Value(Json::arrayValue);
    flash["size_hex"] = "0x80000";
    flash["writable"] = false;
    list["regions"].append(vram);
    list["regions"].append(flash);
    _caller->routes["GET /api/v1/emulator/emu-1/memory/regions"] = {200, list};
    Json::Value args;
    args["action"] = "regions";
    mcp::ToolResult result = RunTool(*_registry, "memory_access", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("sprinter.vram (vram) 0x40000"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("neogs.flash 0x80000 read-only"), std::string::npos) << result.text;

    Json::Value read;
    read["region"] = "neogs.ram";
    read["offset"] = "0x01000";
    _caller->routes["GET /api/v1/emulator/emu-1/memory/region/neogs.ram?offset=0x1000&length=16&format=hex"] = {200, read};
    args = Json::Value();
    args["action"] = "read";
    args["space"] = "neogs.ram";
    args["offset"] = "0x1000";
    args["length"] = 16;
    result = RunTool(*_registry, "memory_access", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("16 bytes of neogs.ram"), std::string::npos) << result.text;

    Json::Value wrote;
    wrote["region"] = "sprinter.vram";
    wrote["bytes_written"] = 3;
    _caller->routes["POST /api/v1/emulator/emu-1/memory/region/vram"] = {200, wrote};
    args = Json::Value();
    args["action"] = "write";
    args["space"] = "vram";
    args["offset"] = "#17F0";
    args["hex"] = "00 00 A8";
    result = RunTool(*_registry, "memory_access", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    const FakeApiCaller::RecordedCall* call = _caller->Last("POST", "/api/v1/emulator/emu-1/memory/region/vram");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["hex"].asString(), "00 00 A8");
    EXPECT_EQ(call->body["offset"].asString(), "#17F0");

    Json::Value poke;
    poke["bytes_written"] = 2;
    _caller->routes["POST /api/v1/emulator/emu-1/memory/write"] = {200, poke};
    args = Json::Value();
    args["action"] = "write";
    args["offset"] = "#5C00";
    args["hex"] = "3E07";
    result = RunTool(*_registry, "memory_access", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    call = _caller->Last("POST", "/api/v1/emulator/emu-1/memory/write");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["address"].asUInt(), 0x5C00u);
    ASSERT_EQ(call->body["data"].size(), 2u);
    EXPECT_EQ(call->body["data"][0].asUInt(), 0x3Eu);
    EXPECT_EQ(call->body["data"][1].asUInt(), 0x07u);

    const size_t calls = _caller->calls.size();
    auto request = [](const char* action, const char* space, const char* offset, const char* hex, const char* path) {
        Json::Value a;
        a["action"] = action;
        if (space)
            a["space"] = space;
        if (offset)
            a["offset"] = offset;
        if (hex)
            a["hex"] = hex;
        if (path)
            a["path"] = path;
        return a;
    };
    for (const Json::Value& bad : {request("write", "vram", nullptr, nullptr, nullptr), request("save", "cpu", nullptr, nullptr, "x"),
                                   request("load", "vram", nullptr, nullptr, nullptr), request("peek", nullptr, nullptr, nullptr, nullptr),
                                   request("write", nullptr, "zz", "00", nullptr), request("write", nullptr, "0", "0G", nullptr)})
        EXPECT_TRUE(RunTool(*_registry, "memory_access", bad, *_caller).isError) << bad.toStyledString();
    EXPECT_EQ(_caller->calls.size(), calls) << "refused before the WebAPI";
}

/// time_travel memory_at / memory_diff: a memory at a past checkpoint and what changed, through POST /ttd/memory-at
/// and /ttd/memory-diff; coverage_scan passes space; missing options never reach the WebAPI
TEST_F(McpTools_Test, TimeTravel_MemoryAtMemoryDiffAndCoverageSpace)
{
    Json::Value at;
    at["space"] = "sprinter.vram";
    at["offset"] = 0x4805;
    at["length"] = 2;
    at["at_frame"] = 7;
    at["exact"] = true;
    at["hex"] = "39AA";
    _caller->routes["POST /api/v1/emulator/emu-1/ttd/memory-at"] = {200, at};
    Json::Value args;
    args["action"] = "memory_at";
    args["space"] = "vram";
    args["frame"] = 7;
    args["offset"] = "0x4805";
    args["length"] = 2;
    args["tinframe"] = 25000;
    mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    const FakeApiCaller::RecordedCall* call = _caller->Last("POST", "/api/v1/emulator/emu-1/ttd/memory-at");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["tinframe"].asUInt(), 25000u) << "a point inside the frame reaches the WebAPI (it was dropped)";
    EXPECT_EQ(call->body["space"].asString(), "vram");
    EXPECT_EQ(call->body["offset"].asString(), "0x4805");
    EXPECT_EQ(call->body["frame"].asUInt(), 7u);
    EXPECT_NE(result.text.find("2 bytes of sprinter.vram at offset 18437 as at frame 7: 39AA"), std::string::npos) << result.text;

    Json::Value diff;
    diff["space"] = "ram";
    diff["changed_bytes"] = 3;
    diff["at_from"] = 1;
    diff["at_to"] = 9;
    Json::Value range;
    range["offset"] = 0x1C78;
    range["length"] = 3;
    diff["ranges"].append(range);
    _caller->routes["POST /api/v1/emulator/emu-1/ttd/memory-diff"] = {200, diff};
    args = Json::Value();
    args["action"] = "memory_diff";
    args["space"] = "ram5";
    args["from_frame"] = 1;
    args["to_frame"] = 9;
    result = RunTool(*_registry, "time_travel", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("3 bytes differ between frame 1 and frame 9 (offset+length: 7288+3)"), std::string::npos)
        << result.text;

    Json::Value scan;
    scan["index_available"] = true;
    scan["frames"] = Json::Value(Json::arrayValue);
    _caller->routes["GET /api/v1/emulator/emu-1/ttd/coverage/scan?space=vram&kind=written&addr_from=0x4805&addr_to=0x4805"] =
        {200, scan};
    args = Json::Value();
    args["action"] = "coverage_scan";
    args["space"] = "vram";
    args["kind"] = "written";
    args["addr_from"] = "0x4805";
    args["addr_to"] = "0x4805";
    result = RunTool(*_registry, "time_travel", args, *_caller);
    EXPECT_FALSE(result.isError) << result.text;
    EXPECT_TRUE(_caller->Saw("GET", "/api/v1/emulator/emu-1/ttd/coverage/scan?space=vram&kind=written&addr_from=0x4805&addr_to=0x4805"));

    const size_t calls = _caller->calls.size();
    args = Json::Value();
    args["action"] = "memory_at";
    args["space"] = "vram";
    EXPECT_TRUE(RunTool(*_registry, "time_travel", args, *_caller).isError) << "no frame";
    args["action"] = "memory_diff";
    args["from_frame"] = 1;
    EXPECT_TRUE(RunTool(*_registry, "time_travel", args, *_caller).isError) << "no to_frame";
    args["to_frame"] = 2;
    args["tinframe"] = 100;
    EXPECT_TRUE(RunTool(*_registry, "time_travel", args, *_caller).isError) << "memory_diff takes no tinframe";
    EXPECT_EQ(_caller->calls.size(), calls);

    // Space cpu without frame: the machine now, said so in the text
    Json::Value now;
    now["space"] = "cpu";
    now["offset"] = 0x9000;
    now["length"] = 2;
    now["at_frame"] = 40;
    now["at_tinframe"] = 1234;
    now["live"] = true;
    now["exact"] = true;
    now["hex"] = "A15A";
    _caller->routes["POST /api/v1/emulator/emu-1/ttd/memory-at"] = {200, now};
    args = Json::Value();
    args["action"] = "memory_at";
    args["space"] = "cpu";
    args["offset"] = "0x9000";
    args["length"] = 2;
    result = RunTool(*_registry, "time_travel", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_FALSE(_caller->Last("POST", "/api/v1/emulator/emu-1/ttd/memory-at")->body.isMember("frame"));
    EXPECT_NE(result.text.find("as at frame 40 t=1234 (the machine now): A15A"), std::string::npos) << result.text;
}

/// memory_at / memory_series take a Z80 address as find_last does ('addr', with 'length'): the CPU's space. Agents
/// send it so (agent efficiency R3: 6 refused calls in 12 runs)
TEST_F(McpTools_Test, TimeTravel_MemoryAtAndSeriesTakeAddr)
{
    _caller->routes["POST /api/v1/emulator/emu-1/ttd/memory-at"] = {200, Json::Value(Json::objectValue)};
    _caller->routes["POST /api/v1/emulator/emu-1/ttd/memory-series"] = {200, Json::Value(Json::objectValue)};
    Json::Value args;
    args["action"] = "memory_at";
    args["addr"] = "0x8150";
    args["frame"] = 694;
    args["length"] = 32;
    mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    const FakeApiCaller::RecordedCall* call = _caller->Last("POST", "/api/v1/emulator/emu-1/ttd/memory-at");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["space"].asString(), "cpu");
    EXPECT_EQ(call->body["offset"].asUInt(), 0x8150u);
    EXPECT_EQ(call->body["length"].asUInt(), 32u);
    EXPECT_EQ(call->body["frame"].asUInt(), 694u);

    args = Json::Value();
    args["action"] = "memory_series";
    args["addr"] = "0x814D";
    args["length"] = 2;
    args["changes_only"] = true;
    result = RunTool(*_registry, "time_travel", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    call = _caller->Last("POST", "/api/v1/emulator/emu-1/ttd/memory-series");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["ranges"].asString(), "0x814D:2");
    args.removeMember("length");
    ASSERT_FALSE(RunTool(*_registry, "time_travel", args, *_caller).isError);
    EXPECT_EQ(_caller->Last("POST", "/api/v1/emulator/emu-1/ttd/memory-series")->body["ranges"].asString(), "0x814D:1");

    // A bad address is refused before any call
    const size_t calls = _caller->calls.size();
    args["addr"] = "0x10000";
    EXPECT_TRUE(RunTool(*_registry, "time_travel", args, *_caller).isError);
    args["action"] = "memory_at";
    args["frame"] = 1;
    EXPECT_TRUE(RunTool(*_registry, "time_travel", args, *_caller).isError);
    EXPECT_EQ(_caller->calls.size(), calls);
}

/// time_travel memory_series / screen_at (PLAN #122 S1, V2) and memory_at's moment (E4): the options reach POST
/// /ttd/memory-series and /ttd/screen-at under the verb's names, the rows and the shown screens are in the text (an
/// agent may read only it), a picture goes as an image block; missing options never reach the WebAPI
TEST_F(McpTools_Test, TimeTravel_MemorySeriesScreenAtAndMoment)
{
    Json::Value series;
    Json::Value range;
    range["space"] = "cpu";
    range["offset"] = 0x5B00;
    range["length"] = 2;
    series["ranges"].append(range);
    range["space"] = "ram";
    range["offset"] = 0x1C000;
    range["length"] = 1;
    series["ranges"].append(range);
    series["format"] = "hex";
    series["from_frame"] = 10;
    series["to_frame"] = 12;
    series["step"] = 1;
    series["changes_only"] = true;
    series["moment_text"] = "each row: the start of its frame, before its first instruction";
    for (int f : {10, 12})
    {
        Json::Value row;
        row["frame"] = f;
        row["exact"] = true;
        row["at_tinframe"] = 7;
        row["data"].append(f == 10 ? "0102" : "0304");
        row["data"].append("FF");
        if (f == 12)
            row["changed"].append(0);
        series["rows"].append(row);
    }
    series["row_count"] = 2;
    series["frames_read"] = 3;
    series["restored_frames"] = 0;
    series["truncated"] = true;
    series["next_from_frame"] = 13;
    _caller->routes["POST /api/v1/emulator/emu-1/ttd/memory-series"] = {200, series};
    Json::Value args;
    args["action"] = "memory_series";
    args["memory_ranges"] = "0x5B00:2, ram:0x1C000:1";
    args["from_frame"] = 10;
    args["to_frame"] = 12;
    args["changes_only"] = true;
    args["limit"] = 2;
    mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    const FakeApiCaller::RecordedCall* call = _caller->Last("POST", "/api/v1/emulator/emu-1/ttd/memory-series");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["ranges"].asString(), "0x5B00:2, ram:0x1C000:1");
    EXPECT_EQ(call->body["format"].asString(), "hex") << "readable bytes by default on MCP";
    EXPECT_TRUE(call->body["changes_only"].asBool());
    EXPECT_EQ(call->body["limit"].asUInt(), 2u);
    EXPECT_NE(result.text.find("2 row(s) of 3 frame(s) read (frames 10..12 step 1), changes only"), std::string::npos)
        << result.text;
    EXPECT_NE(result.text.find("before its first instruction"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("[0] cpu:0x5B00+2 [1] ram:0x1C000+1"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("frame 10: 0102 FF"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("frame 12 changed [0]: 0304 FF"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("go on with from_frame=13"), std::string::npos) << result.text;
    // A list of ranges and an explicit format pass through
    args["memory_ranges"] = Json::Value(Json::arrayValue);
    args["memory_ranges"].append("0x4000:16");
    args["data_format"] = "base64";
    ASSERT_FALSE(RunTool(*_registry, "time_travel", args, *_caller).isError);
    call = _caller->Last("POST", "/api/v1/emulator/emu-1/ttd/memory-series");
    EXPECT_TRUE(call->body["ranges"].isArray());
    EXPECT_EQ(call->body["format"].asString(), "base64");

    Json::Value screen;
    screen["frame"] = 11;
    screen["which"] = "shown";
    screen["format"] = "png";
    screen["mime"] = "image/png";
    screen["width"] = 320;
    screen["height"] = 256;
    screen["data"] = "iVBORw0KGgo=";
    screen["border"] = 2;
    screen["moment_text"] = "the final picture of frame 11";
    screen["shown"]["at_start"]["screen"] = "normal";
    screen["shown"]["at_start"]["page"] = 5;
    screen["shown"]["at_end"]["screen"] = "shadow";
    screen["shown"]["at_end"]["page"] = 7;
    screen["shown"]["changed_during_frame"] = true;
    Json::Value flip;
    flip["tinframe"] = 3000;
    flip["screen"] = "shadow";
    screen["shown"]["flips"].append(flip);
    _caller->routes["POST /api/v1/emulator/emu-1/ttd/screen-at"] = {200, screen};
    args = Json::Value();
    args["action"] = "screen_at";
    args["frame"] = 11;
    args["which"] = "shown";
    args["screen_format"] = "png";
    args["area"] = "screen";
    result = RunTool(*_registry, "time_travel", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    call = _caller->Last("POST", "/api/v1/emulator/emu-1/ttd/screen-at");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["frame"].asUInt(), 11u);
    EXPECT_EQ(call->body["format"].asString(), "png");
    EXPECT_EQ(call->body["area"].asString(), "screen");
    EXPECT_EQ(result.imageData, "iVBORw0KGgo=");
    EXPECT_EQ(result.imageMimeType, "image/png");
    EXPECT_NE(result.text.find("Frame 11 320x256 png (shown): the final picture of frame 11"), std::string::npos)
        << result.text;
    EXPECT_NE(result.text.find("Shown at the start: normal (page 5), at the end: shadow (page 7); it changed during "
                               "the frame (shadow at t=3000)"),
              std::string::npos)
        << result.text;

    // memory_at: the moment in words (E4)
    Json::Value at;
    at["space"] = "ram";
    at["offset"] = 0;
    at["length"] = 1;
    at["at_frame"] = 7;
    at["exact"] = true;
    at["hex"] = "00";
    at["moment_text"] = "the start of frame 7, before its first instruction";
    _caller->routes["POST /api/v1/emulator/emu-1/ttd/memory-at"] = {200, at};
    args = Json::Value();
    args["action"] = "memory_at";
    args["space"] = "ram";
    args["frame"] = 7;
    result = RunTool(*_registry, "time_travel", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("as at frame 7 - the start of frame 7, before its first instruction: 00"), std::string::npos)
        << result.text;

    const size_t calls = _caller->calls.size();
    args = Json::Value();
    args["action"] = "memory_series";
    EXPECT_TRUE(RunTool(*_registry, "time_travel", args, *_caller).isError) << "no memory_ranges";
    args["action"] = "screen_at";
    EXPECT_TRUE(RunTool(*_registry, "time_travel", args, *_caller).isError) << "no frame";
    EXPECT_EQ(_caller->calls.size(), calls);
}

// reverse_continue first_per_pc reaches the WebAPI; the PCs without a hit are in the text; find_last refuses it
TEST_F(McpTools_Test, TimeTravel_ReverseContinueFirstPerPc)
{
    Json::Value reply;
    reply["matched"] = true;
    reply["pc"] = 0x8200;
    reply["count"] = 1;
    reply["truncated"] = false;
    Json::Value hit;
    hit["frame"] = 12;
    hit["tinframe"] = 300;
    hit["t"] = 840300;
    hit["pc"] = 0x8200;
    hit["phys_page"] = 2;
    reply["hits"].append(hit);
    reply["pcs_without_hit"].append(0x9999);
    _caller->routes["POST /api/v1/emulator/emu-1/ttd/reverse-continue"] = {200, reply};
    Json::Value args;
    args["action"] = "reverse_continue";
    args["pcs"].append("0x8200");
    args["pcs"].append("0x9999");
    args["first_per_pc"] = true;
    mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_TRUE(_caller->Last("POST", "/api/v1/emulator/emu-1/ttd/reverse-continue")->body["first_per_pc"].asBool());
    EXPECT_NE(result.text.find("PC 0x8200"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("No hit in the window: 0x9999"), std::string::npos) << result.text;

    args = Json::Value();
    args["action"] = "find_last";
    args["addr"] = "0x8000";
    args["first_per_pc"] = true;
    EXPECT_TRUE(RunTool(*_registry, "time_travel", args, *_caller).isError);
}

// The loopback client sends the path the tools built: their percent-encoding is kept, not
// encoded a second time (a screenshot "scratch/a.png" was saved as "scratch%2Fa.png")
TEST(McpRequestPath_Test, EncodedQueryIsSentAsBuilt)
{
    const std::string path = "/api/v1/emulator/id/capture/screen?path=" + mcp::UrlEncodeSegment("scratch/a b.png") + "&area=screen";

    EXPECT_EQ(mcp::PrepareRequestPath(path), "/api/v1/emulator/id/capture/screen?path=scratch%2Fa%20b.png&area=screen");
}

TEST(McpRequestPath_Test, RawCharactersAreStillEscaped)
{
    EXPECT_EQ(mcp::PrepareRequestPath("/symbols/lookup?address=#5800"), "/symbols/lookup?address=%235800");
    EXPECT_EQ(mcp::PrepareRequestPath("/x?name=a+b c"), "/x?name=a%2Bb%20c");
}

// capture_media screenshot with layer (design-layer-capture.md): the words go to the route, the answer says which layer of which Next frame
TEST_F(McpTools_Test, CaptureMedia_Screenshot_ForwardsTheLayerAndAlphaAndNamesTheFrame)
{
    Json::Value body;
    body["status"] = "success";
    body["layer"] = "ids";
    body["format"] = "png";
    body["alpha"] = false;
    body["width"] = 640;
    body["height"] = 512;
    body["size"] = 321;
    body["frame"]["sequence"] = 42;
    body["frame"]["frame_number"] = 1234;
    body["legend"][0]["id"] = 0;
    body["legend"][0]["name"] = "fallback";
    body["legend"][0]["colour"] = "#404040";
    body["legend"][1]["id"] = 5;
    body["legend"][1]["name"] = "sprite";
    body["legend"][1]["colour"] = "#FF3030";
    body["data"] = "iVBORw0KGgo=";
    const std::string route = "/api/v1/emulator/emu-1/capture/screen?layer=ids&alpha=false";
    _caller->routes["GET " + route] = {200, body};

    Json::Value args;
    args["action"] = "screenshot";
    args["layer"] = "ids";
    args["alpha"] = false;
    mcp::ToolResult result = RunTool(*_registry, "capture_media", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_TRUE(_caller->Saw("GET", route));
    EXPECT_NE(result.text.find("layer ids of Next frame #42"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("layer ids of Next frame #42, opaque"), std::string::npos) << "the ids image has no alpha: " << result.text;
    EXPECT_NE(result.text.find("5=sprite(#FF3030)"), std::string::npos) << "the legend of the ids image is in the text: " << result.text;
    EXPECT_FALSE(result.structured.isMember("data"));
}

TEST_F(McpTools_Test, CaptureMedia_Screenshot_ALayerRefusalIsAnErrorWithItsReason)
{
    Json::Value refusal;
    refusal["error"] = "Conflict";
    refusal["message"] = "Layer capture is off: switch it on";
    refusal["kind"] = "layer-capture-off";
    _caller->routes["GET /api/v1/emulator/emu-1/capture/screen?layer=tilemap"] = {409, refusal};

    Json::Value args;
    args["action"] = "screenshot";
    args["layer"] = "tilemap";
    mcp::ToolResult result = RunTool(*_registry, "capture_media", args, *_caller);

    EXPECT_TRUE(result.isError);
    EXPECT_NE(result.text.find("Layer capture is off"), std::string::npos) << result.text;
}

TEST_F(McpTools_Test, InspectState_NextPixelAspect_SummarizesTheWinnerAndEachLayersReason)
{
    Json::Value report;
    report["available"] = true;
    report["ok"] = true;
    report["pixel"]["x"] = 105;
    report["pixel"]["y"] = 87;
    report["pixel"]["subpixel"] = 0;
    report["winner"]["layer"] = "sprite";
    report["colour"]["rgb"] = "#FF0000";
    report["layer_order"] = "SLU";
    report["layers"]["ula"]["opaque"] = true;
    report["layers"]["ula"]["rgb"] = "#000000";
    report["layers"]["ula"]["why"] = "layer order SLU: sprite above ula";
    report["layers"]["layer2"]["opaque"] = false;
    report["layers"]["layer2"]["why"] = "Layer 2 disabled (port #123B bit 1 / NR #69 bit 7)";
    report["layers"]["tilemap"]["opaque"] = false;
    report["layers"]["tilemap"]["why"] = "tilemap disabled (NR #6B bit 7)";
    report["layers"]["sprites"]["opaque"] = true;
    report["layers"]["sprites"]["rgb"] = "#FF0000";
    report["layers"]["sprites"]["why"] = "wins (layer order SLU)";
    _caller->routes["GET /api/v1/emulator/emu-1/state/next/pixel?x=105&y=87"] = {200, report};
    Json::Value args;
    args["aspects"].append("next_pixel");
    args["nr_x"] = "105";
    args["nr_y"] = "87";
    mcp::ToolResult result = RunTool(*_registry, "inspect_state", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("[next_pixel] (105,87) sub 0: sprite #FF0000, layer order SLU"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("ula: painted #000000 - layer order SLU: sprite above ula"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("layer2: - - Layer 2 disabled"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("sprites: painted #FF0000 - wins (layer order SLU)"), std::string::npos) << result.text;
}

TEST_F(McpTools_Test, CaptureMedia_Screenshot_ALayerWithoutAlphaSaysItIsFlattened)
{
    Json::Value body;
    body["status"] = "success";
    body["layer"] = "tilemap";
    body["format"] = "rgba";
    body["alpha"] = false;
    body["width"] = 640;
    body["height"] = 512;
    body["size"] = 1310720;
    body["frame"]["sequence"] = 7;
    body["data"] = "AAAA";
    const std::string route = "/api/v1/emulator/emu-1/capture/screen?format=rgba&layer=tilemap&alpha=false";
    _caller->routes["GET " + route] = {200, body};

    Json::Value args;
    args["action"] = "screenshot";
    args["layer"] = "tilemap";
    args["alpha"] = false;
    args["format"] = "rgba";
    mcp::ToolResult result = RunTool(*_registry, "capture_media", args, *_caller);

    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_TRUE(_caller->Saw("GET", route));
    EXPECT_NE(result.text.find("layer tilemap of Next frame #7, flattened"), std::string::npos) << result.text;
}

/// memory_access read carries the bytes in the text (clients that hand the model only content[] see them); 'address'
/// is an alias of 'offset' (an agent writing it read from 0 before), both at once is an error
TEST_F(McpTools_Test, MemoryAccess_ReadBytesInTheTextAndAddressAlias)
{
    Json::Value dump;
    dump["address"] = "0x5C00";
    dump["format"] = "hexdump";
    dump["hexdump"] = "0x5C00: FF 00 3E 07  |..>.|\n";
    _caller->routes["GET /api/v1/emulator/emu-1/memory/read/0x5C00?length=4"] = {200, dump};
    Json::Value args;
    args["action"] = "read";
    args["address"] = "0x5C00";
    args["length"] = 4;
    mcp::ToolResult result = RunTool(*_registry, "memory_access", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_TRUE(_caller->Saw("GET", "/api/v1/emulator/emu-1/memory/read/0x5C00?length=4")) << "address is the offset";
    EXPECT_NE(result.text.find("0x5C00: FF 00 3E 07"), std::string::npos) << result.text;

    Json::Value region;
    region["region"] = "neogs.ram";
    region["offset"] = "0x10000";
    for (unsigned b : {0x01u, 0x02u, 0xA8u})
        region["data"].append(b);
    _caller->routes["GET /api/v1/emulator/emu-1/memory/region/neogs.ram?offset=0x10000&length=3&format=hex"] = {200, region};
    args = Json::Value();
    args["action"] = "read";
    args["space"] = "neogs.ram";
    args["offset"] = "0x10000";
    args["length"] = 3;
    result = RunTool(*_registry, "memory_access", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("0x010000: 01 02 A8"), std::string::npos) << "offsets past 64K keep their digits\n" << result.text;

    const size_t calls = _caller->calls.size();
    args = Json::Value();
    args["action"] = "read";
    args["address"] = "0x5C00";
    args["offset"] = "0x4000";
    result = RunTool(*_registry, "memory_access", args, *_caller);
    EXPECT_TRUE(result.isError);
    EXPECT_EQ(_caller->calls.size(), calls) << "a conflicting request never reaches the WebAPI";
}

/// bp_list writes one line per breakpoint: id, address, access, hits; non-defaults (off, mode, group, note) only
TEST_F(McpTools_Test, ControlExecution_BpListOneLinePerBreakpoint)
{
    Json::Value list;
    Json::Value bp;
    bp["id"] = 1;
    bp["address"] = 0x38;
    bp["type"] = "memory";
    bp["execute"] = true;
    bp["read"] = false;
    bp["write"] = false;
    bp["hit_count"] = 3;
    bp["active"] = true;
    bp["hit_mode"] = "always";
    bp["group"] = "default";
    bp["note"] = "";
    list["breakpoints"].append(bp);
    bp["id"] = 2;
    bp["address"] = 0x5C3A;
    bp["execute"] = false;
    bp["write"] = true;
    bp["hit_count"] = 0;
    bp["active"] = false;
    bp["note"] = "sysvars";
    list["breakpoints"].append(bp);
    list["count"] = 2;
    _caller->routes["GET /api/v1/emulator/emu-1/breakpoints"] = {200, list};

    Json::Value args;
    args["action"] = "bp_list";
    mcp::ToolResult result = RunTool(*_registry, "control_execution", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("\n#1 0x0038 X hits 3\n"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("\n#2 0x5C3A W hits 0 off \"sysvars\""), std::string::npos) << result.text;
    EXPECT_EQ(result.structured["count"].asUInt(), 2u);
}

/// A small structured result as key=value text: nested keys joined with '.', scalar arrays inline, the rest counted
// The answer to a value outside an enumerated set (E1): the refused value, the nearest valid one, every valid one
TEST(McpToolUtils_Test, EditDistanceIsLevenshteinWithoutCase)
{
    EXPECT_EQ(mcp::EditDistance("kitten", "sitting"), 3u);
    EXPECT_EQ(mcp::EditDistance("", "abc"), 3u);
    EXPECT_EQ(mcp::EditDistance("abc", ""), 3u);
    EXPECT_EQ(mcp::EditDistance("Remove", "remove"), 0u);
    EXPECT_EQ(mcp::EditDistance("slots_plugg", "slots_plug"), 1u);
}

TEST(McpToolUtils_Test, NearestMatchSuggestsOnlyACloseValue)
{
    const std::vector<std::string> actions = {"slots_plug", "slots_remove", "slots_set", "status"};

    EXPECT_EQ(mcp::NearestMatch("slots_plugg", actions), "slots_plug") << "one letter away";
    EXPECT_EQ(mcp::NearestMatch("staus", actions), "status");
    EXPECT_EQ(mcp::NearestMatch("remove", actions), "slots_remove") << "far by distance, but a part of the valid name";
    EXPECT_EQ(mcp::NearestMatch("rewind", actions), "") << "nothing close: no suggestion";
    EXPECT_EQ(mcp::NearestMatch("", actions), "");
    EXPECT_EQ(mcp::NearestMatch("x", {"a", "b"}), "") << "a one-letter name is not a suggestion for another";
}

TEST(McpToolUtils_Test, UnknownValueTextListsTheValidOnes)
{
    const std::vector<std::string> actions = {"slots_plug", "slots_remove"};

    EXPECT_EQ(mcp::UnknownValueText("action", "slots_plugg", actions),
              "Unknown action 'slots_plugg'. Did you mean 'slots_plug'? Valid actions: slots_plug, slots_remove");
    EXPECT_EQ(mcp::UnknownValueText("mode", "zzz", {"strict", "tolerant"}), "Unknown mode 'zzz'. Valid modes: strict, tolerant");
    EXPECT_EQ(mcp::UnknownValueText("action", "", actions, "tool: "),
              "tool: Unknown action ''. Valid actions: slots_plug, slots_remove");

    Json::Value property;
    mcp::SetSchemaEnum(property, actions);
    ASSERT_EQ(property["enum"].size(), 2u);
    EXPECT_EQ(property["enum"][0].asString(), "slots_plug");
    EXPECT_EQ(property["enum"][1].asString(), "slots_remove");
}

TEST(McpToolUtils_Test, FlatFieldsShowsTheValues)
{
    Json::Value v;
    v["model"] = "Pentagon";
    v["ram_kb"] = 128;
    v["port_0x7FFD"]["value_hex"] = "0x10";
    v["pages"].append(5);
    v["pages"].append(7);
    v["name"] = "Screen 0 (normal)";
    v["hz"] = 3584000.0;
    EXPECT_EQ(mcp::FlatFields(v),
              "hz=3584000 model=Pentagon name=\"Screen 0 (normal)\" pages=[5,7] port_0x7FFD.value_hex=0x10 ram_kb=128");
    const std::string cut = mcp::FlatFields(v, 30);
    EXPECT_NE(cut.find("more field(s)"), std::string::npos) << cut;
    EXPECT_LE(cut.find(" ..."), 30u) << cut;
}

/// Calls whose text was a headline only carry their fields as key=value (AppendFields)
TEST_F(McpTools_Test, JoystickStatus_FieldsInTheText)
{
    Json::Value body;
    body["kempston"]["connected"] = true;
    body["kempston"]["state_hex"] = "0x10";
    _caller->routes["GET /api/v1/emulator/emu-1/joystick"] = {200, body};
    Json::Value args;
    args["action"] = "status";
    mcp::ToolResult result = RunTool(*_registry, "joystick_input", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("Joystick status [target emu-1]\nkempston.connected=true kempston.state_hex=0x10"),
              std::string::npos) << result.text;
}

/// screen_attributes writes the grid as attribute bytes, one row of cells per line
TEST_F(McpTools_Test, InspectState_ScreenAttributesGridInTheText)
{
    Json::Value body;
    body["available"] = true;
    body["model"] = "Pentagon";
    body["cols"] = 2;
    body["rows"] = 2;
    Json::Value screen;
    for (int i = 0; i < 4; ++i)
    {
        Json::Value cell;
        cell["ink"] = i;
        cell["paper"] = 7;
        cell["bright"] = i == 1;
        cell["flash"] = i == 3;
        screen["cells"].append(cell);
    }
    body["screens"].append(screen);
    _caller->routes["GET /api/v1/emulator/emu-1/state/screen/attributes"] = {200, body};
    Json::Value args;
    args["aspects"].append("screen_attributes");
    mcp::ToolResult result = RunTool(*_registry, "inspect_state", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("screen 0:\n  3879\n  3ABB"), std::string::npos) << result.text;
}

/// manage_symbols list: from / to go to the WebAPI as numbers, name filters by substring, the text lists the labels
TEST_F(McpTools_Test, ManageSymbols_ListFiltersAndWritesTheLabels)
{
    Json::Value body;
    body["total"] = 3;
    for (const auto& [name, address] : {std::pair<const char*, int>{"PRINT_OUT", 0x09F4}, {"PO_CHAR", 0x0B65}, {"CLS", 0x0D6B}})
    {
        Json::Value label;
        label["name"] = name;
        label["address"] = address;
        label["type"] = "code";
        body["labels"].append(label);
    }
    body["count"] = 3;
    _caller->routes["GET /api/v1/emulator/emu-1/labels?from=2048&to=4095"] = {200, body};
    Json::Value args;
    args["action"] = "list";
    args["from"] = "0x0800";
    args["to"] = "$0FFF";
    args["name"] = "print";
    mcp::ToolResult result = RunTool(*_registry, "manage_symbols", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_TRUE(_caller->Saw("GET", "/api/v1/emulator/emu-1/labels?from=2048&to=4095"));
    EXPECT_NE(result.text.find(": 1 of 3\n0x09F4 PRINT_OUT code"), std::string::npos) << result.text;
    EXPECT_EQ(result.structured["count"].asUInt(), 1u);

    args["from"] = "zz";
    EXPECT_TRUE(RunTool(*_registry, "manage_symbols", args, *_caller).isError);
}

/// bp_add switches the breakpoints feature on when it is off (a breakpoint never fires without it) and says so
TEST_F(McpTools_Test, ControlExecution_BpAddSwitchesTheBreakpointsFeatureOn)
{
    _caller->routes["POST /api/v1/emulator/emu-1/breakpoints"] = {200, Json::Value(Json::objectValue)};
    Json::Value off;
    off["enabled"] = false;
    _caller->routes["GET /api/v1/emulator/emu-1/feature/breakpoints"] = {200, off};
    _caller->routes["PUT /api/v1/emulator/emu-1/feature/breakpoints"] = {200, Json::Value(Json::objectValue)};
    Json::Value args;
    args["action"] = "bp_add";
    args["address"] = "0x0038";
    mcp::ToolResult result = RunTool(*_registry, "control_execution", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    const FakeApiCaller::RecordedCall* put = _caller->Last("PUT", "/api/v1/emulator/emu-1/feature/breakpoints");
    ASSERT_NE(put, nullptr) << "the feature is switched on";
    EXPECT_TRUE(put->body["enabled"].asBool());
    EXPECT_NE(result.text.find("switched on"), std::string::npos) << result.text;

    Json::Value on;
    on["enabled"] = true;
    _caller->routes["GET /api/v1/emulator/emu-1/feature/breakpoints"] = {200, on};
    auto puts = [this] {
        size_t n = 0;
        for (const auto& call : _caller->calls)
            n += call.method == "PUT" ? 1 : 0;
        return n;
    };
    const size_t putsBefore = puts();
    result = RunTool(*_registry, "control_execution", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_EQ(result.text.find("feature"), std::string::npos) << "nothing to say when it is on\n" << result.text;
    EXPECT_EQ(puts(), putsBefore) << "no PUT when the feature is on";
}

/// resolve writes the answer: name, address, bank, type, comment
TEST_F(McpTools_Test, ManageSymbols_ResolveAnswerInTheText)
{
    Json::Value body;
    body["found"] = true;
    body["label"]["name"] = "CLS";
    body["label"]["address"] = 0x0D6B;
    body["label"]["bank"] = 3;
    body["label"]["bankType"] = "rom";
    body["label"]["type"] = "code";
    body["label"]["comment"] = "CLS command";
    _caller->routes["GET /api/v1/emulator/emu-1/labels/resolve?name=CLS"] = {200, body};
    Json::Value args;
    args["action"] = "resolve";
    args["name"] = "CLS";
    mcp::ToolResult result = RunTool(*_registry, "manage_symbols", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("CLS = 0x0D6B rom3 code ; CLS command"), std::string::npos) << result.text;
}

/// A region read answering a hex string without spaces still lists every byte
TEST_F(McpTools_Test, MemoryAccess_RegionHexWithoutSpaces)
{
    Json::Value region;
    region["region"] = "neogs.ram";
    region["offset"] = "0x00000";
    region["hex"] = "FF00A8";
    _caller->routes["GET /api/v1/emulator/emu-1/memory/region/neogs.ram?offset=0&length=3&format=hex"] = {200, region};
    Json::Value args;
    args["action"] = "read";
    args["space"] = "neogs.ram";
    args["length"] = 3;
    mcp::ToolResult result = RunTool(*_registry, "memory_access", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("0x0000: FF 00 A8"), std::string::npos) << result.text;
}

/// inspect_state registers shows the full set: the alternate registers, I, R, MEMPTR, IM and the flip-flops
TEST(McpToolUtils_Test, FormatRegistersFull)
{
    Json::Value r;
    r["special"]["pc"] = 0x8000;
    r["special"]["sp"] = 0x5BFF;
    r["special"]["i"] = 0x3F;
    r["special"]["r"] = 0x12;
    r["special"]["memptr"] = 0x0038;
    r["main"]["af"] = 0x1D74;
    r["alternate"]["af_"] = 0x0044;
    r["interrupt"]["im"] = 1;
    r["interrupt"]["iff1"] = 1;
    r["interrupt"]["iff2"] = 1;
    const std::string brief = mcp::FormatRegisters(r);
    EXPECT_EQ(brief.find("AF'"), std::string::npos) << "steps stay one line: " << brief;
    const std::string full = mcp::FormatRegisters(r, true);
    EXPECT_NE(full.find("AF'=0x0044"), std::string::npos) << full;
    EXPECT_NE(full.find("I=0x3F R=0x12 MEMPTR=0x0038 IM 1 IFF1=1 IFF2=1"), std::string::npos) << full;
    EXPECT_EQ(full.find("frame"), std::string::npos) << "a card CPU's registers carry no frame: " << full;
    r["special"]["frame"] = 4021;
    r["special"]["t"] = 35012;
    EXPECT_NE(mcp::FormatRegisters(r, true).find("IFF2=1 frame 4021 T 35012"), std::string::npos);
}

/// RunSeries frees its chain when the series ends: the closure used to hold itself, so the steps and the `done`
/// callback (and whatever they captured) leaked on every series tool call (BUGS.md 2026-10-11 #7)
TEST(McpToolUtils_Test, RunSeriesFreesTheChainWhenItEnds)
{
    auto sentinel = std::make_shared<int>(0);
    const std::weak_ptr<int> watch = sentinel;
    std::function<void(bool)> pending;   // an asynchronous step: it answers later
    bool doneCalled = false;
    {
        std::vector<mcp::SeriesStep> steps;
        steps.push_back([](Json::Value& acc, std::function<void(bool)> next) {
            acc["a"] = 1;
            next(true);
        });
        steps.push_back([&pending](Json::Value& acc, std::function<void(bool)> next) {
            acc["b"] = 2;
            pending = std::move(next);
        });
        mcp::RunSeries(std::move(steps), [sentinel, &doneCalled](Json::Value acc) {
            doneCalled = acc["a"].asInt() == 1 && acc["b"].asInt() == 2;
        });
    }
    sentinel.reset();
    ASSERT_TRUE(pending);
    EXPECT_FALSE(watch.expired()) << "a pending step keeps the chain";

    pending(true);
    pending = nullptr;
    EXPECT_TRUE(doneCalled);
    EXPECT_TRUE(watch.expired()) << "the ended chain is freed";
}

// ===========================================================================
// companion_manage (docs/inprogress/2026-10-16-companion-client)
// ===========================================================================

TEST_F(McpTools_Test, CompanionManage_ListsAndRevokes)
{
    Json::Value list;
    Json::Value c;
    c["id"] = "c-5f2a91";
    c["name"] = "Desk panel";
    c["scopes"].append("run");
    c["scopes"].append("input");
    c["source"] = "paired";
    list["companions"].append(c);
    Json::Value p;
    p["pairing_id"] = "p-7c41d2";
    p["name"] = "Phone";
    p["peer"] = "192.168.1.40";
    list["pairings"].append(p);
    list["approval_available"] = true;
    _caller->routes["GET /api/v1/companions"] = {200, list};

    Json::Value args;
    args["action"] = "list";
    mcp::ToolResult result = RunTool(*_registry, "companion_manage", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("1 companion(s)"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("c-5f2a91 'Desk panel' [run, input] paired"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("1 pairing(s) waiting for the user"), std::string::npos) << result.text;

    Json::Value revoked;
    revoked["revoked"] = true;
    revoked["id"] = "c-5f2a91";
    _caller->routes["DELETE /api/v1/companions/Desk%20panel"] = {200, revoked};
    Json::Value revoke;
    revoke["action"] = "revoke";
    revoke["id"] = "Desk panel";
    result = RunTool(*_registry, "companion_manage", revoke, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("c-5f2a91 revoked"), std::string::npos) << result.text;

    Json::Value noId;
    noId["action"] = "revoke";
    EXPECT_TRUE(RunTool(*_registry, "companion_manage", noId, *_caller).isError);

    Json::Value all;
    all["revoked"] = 3;
    _caller->routes["DELETE /api/v1/companions"] = {200, all};
    Json::Value revokeAll;
    revokeAll["action"] = "revoke_all";
    result = RunTool(*_registry, "companion_manage", revokeAll, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("3 companion(s) revoked"), std::string::npos) << result.text;
}

/// The analysis lists (2026-10-28-ttd-analysis-feedback): an agent may read only the text, so the hits, the frames,
/// the cursor and the banks are in it; the new options reach the WebAPI
TEST_F(McpTools_Test, TimeTravel_AnalysisListsAreInTheText)
{
    Json::Value rc;
    rc["matched"] = true;
    rc["pc"] = 0xC000;
    rc["count"] = 2;
    rc["truncated"] = true;
    rc["next_before"] = 9999;
    for (int page : {3, 1})
    {
        Json::Value hit;
        hit["frame"] = 20 - page;
        hit["tinframe"] = 100;
        hit["t"] = 10000 + page;
        hit["pc"] = 0xC000;
        hit["phys_page"] = page;
        rc["hits"].append(hit);
    }
    _caller->routes["POST /api/v1/emulator/emu-1/ttd/reverse-continue"] = {200, rc};
    Json::Value args;
    args["action"] = "reverse_continue";
    args["pcs"].append("0xC000");
    args["all"] = true;
    args["limit"] = 2;
    args["phys_page"] = "rom";
    args["before_frame"] = 30;
    mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    const FakeApiCaller::RecordedCall* call = _caller->Last("POST", "/api/v1/emulator/emu-1/ttd/reverse-continue");
    ASSERT_NE(call, nullptr);
    EXPECT_TRUE(call->body["all"].asBool());
    EXPECT_EQ(call->body["limit"].asUInt(), 2u);
    EXPECT_EQ(call->body["phys_page"].asString(), "rom");
    EXPECT_EQ(call->body["before_frame"].asUInt(), 30u);
    EXPECT_NE(result.text.find("frame 17 t=100 PC 0xC000 page 3"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("frame 19 t=100 PC 0xC000 page 1"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("before=9999"), std::string::npos) << result.text;

    Json::Value fl;
    fl["found"] = true;
    fl["count"] = 1;
    fl["truncated"] = false;
    Json::Value write;
    write["frame"] = 5;
    write["tinframe"] = 700;
    write["t"] = 4242;
    write["pc"] = 0x8013;
    write["value"] = 5;
    write["old_value"] = 0;
    write["access"] = "write";
    write["space"] = "ram";
    write["addr"] = 0x8101;
    write["phys_page"] = 2;
    fl["hits"].append(write);
    _caller->routes["POST /api/v1/emulator/emu-1/ttd/find-last"] = {200, fl};
    args = Json::Value();
    args["action"] = "find_last";
    args["addr"] = "0x8101";
    args["changes_only"] = true;
    args["all"] = true;
    args["before"] = 123456;
    result = RunTool(*_registry, "time_travel", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    call = _caller->Last("POST", "/api/v1/emulator/emu-1/ttd/find-last");
    ASSERT_NE(call, nullptr);
    EXPECT_TRUE(call->body["changes_only"].asBool());
    EXPECT_EQ(call->body["before"].asUInt64(), 123456u);
    EXPECT_NE(result.text.find("frame 5 t=700 write PC 0x8013 value 5 (was 0) addr 0x8101 page 2"), std::string::npos)
        << result.text;

    Json::Value scan;
    scan["index_available"] = true;
    scan["index_available"] = true;
    scan["scanned_frames"] = 40;
    scan["matching_frames"] = 9;
    scan["first_match"] = 2;
    scan["last_match"] = 39;
    scan["order"] = "newest";
    scan["exact"] = false;
    scan["truncated"] = true;
    scan["next_to_frame"] = 29;
    for (int f : {39, 38, 37, 33, 30})
        scan["frames"].append(f);
    _caller->routes["GET /api/v1/emulator/emu-1/ttd/coverage/scan?addr_from=0x8200&addr_to=0x8200&limit=5&order=newest"] =
        {200, scan};
    args = Json::Value();
    args["action"] = "coverage_scan";
    args["addr_from"] = "0x8200";
    args["addr_to"] = "0x8200";
    args["limit"] = 5;
    args["order"] = "newest";
    result = RunTool(*_registry, "time_travel", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("39-37, 33, 30"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("to_frame=29"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("Not exact"), std::string::npos) << result.text;

    // coverage_rare: the blocks in the text, a CPU address or the page offsets
    Json::Value rare;
    rare["index_available"] = true;
    rare["kind"] = "executed";
    rare["max_frames"] = 2;
    rare["scanned_frames"] = 40;
    rare["unindexed_frames"] = 0;
    rare["distinct_keys"] = 310;
    rare["rare_keys"] = 12;
    rare["rare_blocks"] = 2;
    rare["truncated"] = false;
    Json::Value routine;
    routine["addr_from"] = "0x8200";
    routine["addr_to"] = "0x8212";
    routine["phys_page"] = 2;
    routine["page_offset_from"] = "0x0200";
    routine["page_offset_to"] = "0x0212";
    routine["keys"] = 9;
    for (int f : {3, 4, 5})
        routine["frames"].append(f);
    rare["blocks"].append(routine);
    Json::Value unmapped;
    unmapped["phys_page"] = 3;
    unmapped["page_offset_from"] = "0x0000";
    unmapped["page_offset_to"] = "0x0000";
    unmapped["keys"] = 1;
    unmapped["frames"].append(17);
    rare["blocks"].append(unmapped);
    _caller->routes["GET /api/v1/emulator/emu-1/ttd/coverage/rare?addr_from=0x8000&max_frames=2"] = {200, rare};
    args = Json::Value();
    args["action"] = "coverage_rare";
    args["addr_from"] = "0x8000";
    args["max_frames"] = 2;
    result = RunTool(*_registry, "time_travel", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("12 of 310 executed addresses in at most 2 frames, 2 blocks"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("0x8200..0x8212 page 2 (9 addr): frames 3-5"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("offset 0x0000..0x0000 page 3 (1 addr): frames 17"), std::string::npos) << result.text;

    Json::Value at;
    at["space"] = "cpu";
    at["offset"] = 0x8000;
    at["length"] = 2;
    at["at_frame"] = 7;
    at["exact"] = true;
    at["hex"] = "F30E";
    for (int w = 0; w < 4; ++w)
    {
        Json::Value bank;
        bank["window"] = w;
        bank["addr"] = std::vector<std::string>{"0x0000", "0x4000", "0x8000", "0xC000"}[w];
        bank["name"] = std::vector<std::string>{"ROM 3", "RAM 5", "RAM 2", "RAM 1"}[w];
        at["banks"].append(bank);
    }
    _caller->routes["POST /api/v1/emulator/emu-1/ttd/memory-at"] = {200, at};
    args = Json::Value();
    args["action"] = "memory_at";
    args["space"] = "cpu";
    args["frame"] = 7;
    args["offset"] = "0x8000";
    args["length"] = 2;
    result = RunTool(*_registry, "time_travel", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("0xC000 RAM 1"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("F30E"), std::string::npos) << result.text;
}

// ===========================================================================
// jobs (PLAN #122 S2): async on the long verbs, the jobs tool's routes and its text
// ===========================================================================

TEST_F(McpTools_Test, TimeTravel_AsyncDump_AnswersTheJobInTheText)
{
    Json::Value accepted;
    accepted["job"] = 12;
    accepted["state"] = "queued";
    accepted["kind"] = "ttd.dump";
    accepted["text"] = "Job 12 (ttd.dump: dump path=/tmp/a.ttd) queued on emu-1. Its end: jobs action=wait job=12";
    _caller->routes["POST /api/v1/emulator/emu-1/ttd/dump"] = {202, accepted};

    Json::Value args;
    args["action"] = "dump";
    args["path"] = "/tmp/a.ttd";
    args["async"] = true;
    mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("Job 12 (ttd.dump"), std::string::npos) << "not the dump's summary: " << result.text;
    const FakeApiCaller::RecordedCall* call = _caller->Last("POST", "/api/v1/emulator/emu-1/ttd/dump");
    ASSERT_NE(call, nullptr);
    EXPECT_TRUE(call->body["async"].asBool());

    args["action"] = "status";
    EXPECT_TRUE(RunTool(*_registry, "time_travel", args, *_caller).isError) << "async on a short action";
    args["action"] = "dump";
    args["async"] = "yes";
    EXPECT_TRUE(RunTool(*_registry, "time_travel", args, *_caller).isError) << "async is a boolean";
}

TEST_F(McpTools_Test, Analysis_AsyncBuild_SendsNoWait)
{
    Json::Value accepted;
    accepted["job"] = 7;
    accepted["state"] = "queued";
    accepted["text"] = "Job 7 (analysis.build) queued";
    _caller->routes["POST /api/v1/emulator/emu-1/analysis/build"] = {202, accepted};
    Json::Value args;
    args["action"] = "build";
    args["async"] = true;
    mcp::ToolResult result = RunTool(*_registry, "analysis", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    const FakeApiCaller::RecordedCall* call = _caller->Last("POST", "/api/v1/emulator/emu-1/analysis/build");
    ASSERT_NE(call, nullptr);
    EXPECT_TRUE(call->body["async"].asBool());
    EXPECT_FALSE(call->body.isMember("wait")) << "async and the default wait would be refused together";
    EXPECT_NE(result.text.find("Job 7"), std::string::npos) << result.text;
    EXPECT_EQ(result.text.find("Job 7"), result.text.rfind("Job 7")) << "the job text once: " << result.text;
}

TEST_F(McpTools_Test, Jobs_WaitLongPollsAndAnswersTheText)
{
    Json::Value done;
    done["job"] = 12;
    done["state"] = "done";
    done["ended"] = true;
    done["text"] = "job 12 ttd.dump on emu-1 (dump path=/tmp/a.ttd): done in 41 ms\nSession written";
    _caller->routes["GET /api/v1/jobs/12?wait_ms=45000"] = {200, done};
    Json::Value args;
    args["action"] = "wait";
    args["job"] = 12;
    args["wait_ms"] = 45000;
    mcp::ToolResult result = RunTool(*_registry, "jobs", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("job 12 ttd.dump"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("done"), std::string::npos) << result.text;

    // The default wait, status without the result, cancel, list of every instance and of one
    args.removeMember("wait_ms");
    RunTool(*_registry, "jobs", args, *_caller);
    EXPECT_TRUE(_caller->Saw("GET", "/api/v1/jobs/12?wait_ms=30000"));
    Json::Value status;
    status["action"] = "status";
    status["job"] = "#12";
    status["result"] = false;
    RunTool(*_registry, "jobs", status, *_caller);
    EXPECT_TRUE(_caller->Saw("GET", "/api/v1/jobs/12?result=false"));
    Json::Value cancel;
    cancel["action"] = "cancel";
    cancel["job"] = 12;
    RunTool(*_registry, "jobs", cancel, *_caller);
    EXPECT_TRUE(_caller->Saw("POST", "/api/v1/jobs/12/cancel"));
    Json::Value list;
    list["action"] = "list";
    list["state"] = "active";
    RunTool(*_registry, "jobs", list, *_caller);
    EXPECT_TRUE(_caller->Saw("GET", "/api/v1/jobs?state=active"));
    list["target"] = "auto";
    RunTool(*_registry, "jobs", list, *_caller);
    EXPECT_TRUE(_caller->Saw("GET", "/api/v1/emulator/emu-1/jobs?state=active"));
}

TEST_F(McpTools_Test, Jobs_StartPostsTheVerbAndRefusesBadArguments)
{
    Json::Value accepted;
    accepted["job"] = 3;
    accepted["text"] = "Job 3 (ttd.find-event) queued on emu-1";
    _caller->routes["POST /api/v1/emulator/emu-1/jobs"] = {202, accepted};
    Json::Value args;
    args["action"] = "start";
    args["domain"] = "ttd";
    args["verb"] = "find-event";
    args["options"]["find"] = "exec";
    args["options"]["address"] = "0x8000";
    mcp::ToolResult result = RunTool(*_registry, "jobs", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("Job 3"), std::string::npos) << result.text;
    const FakeApiCaller::RecordedCall* call = _caller->Last("POST", "/api/v1/emulator/emu-1/jobs");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["domain"].asString(), "ttd");
    EXPECT_EQ(call->body["verb"].asString(), "find-event");
    EXPECT_EQ(call->body["find"].asString(), "exec");

    const size_t before = _caller->calls.size();
    Json::Value bad;
    bad["action"] = "wait";
    EXPECT_TRUE(RunTool(*_registry, "jobs", bad, *_caller).isError) << "wait needs a job";
    bad["action"] = "sleep";
    bad["job"] = 1;
    EXPECT_TRUE(RunTool(*_registry, "jobs", bad, *_caller).isError);
    Json::Value noDomain;
    noDomain["action"] = "start";
    noDomain["verb"] = "dump";
    EXPECT_TRUE(RunTool(*_registry, "jobs", noDomain, *_caller).isError);
    for (size_t i = before; i < _caller->calls.size(); ++i)
        EXPECT_NE(_caller->calls[i].path.find("/api/v1/emulator"), std::string::npos)
            << "a refused call sends nothing but the target lookup: " << _caller->calls[i].path;

    // A refusal from the server carries its reason
    Json::Value notFound;
    notFound["error"] = "Not Found";
    notFound["message"] = "no job 99";
    _caller->routes["GET /api/v1/jobs/99"] = {404, notFound};
    Json::Value status;
    status["action"] = "status";
    status["job"] = 99;
    result = RunTool(*_registry, "jobs", status, *_caller);
    EXPECT_TRUE(result.isError);
    EXPECT_NE(result.text.find("no job 99"), std::string::npos) << result.text;
}

/// time_travel inputs (TTD Studio G1): the range, the branch and the kinds reach GET /ttd/inputs under the verb's
/// names, with the text asked for; the answer is that text (an agent may read only it) and the JSON as structured
/// content; missing options never reach the WebAPI
TEST_F(McpTools_Test, TimeTravel_InputsForwardsTheRangeAndAnswersTheText)
{
    Json::Value body;
    body["text"] = "Input 10..20 on branch 1: 2 event(s), 1 hold(s)\nholds:\n  keyboard Q  12:300 .. 15:7\n";
    body["count"] = 2;
    body["spans"].append(Json::Value(Json::objectValue));
    const std::string path = "/api/v1/emulator/emu-1/ttd/inputs?text=true&from_frame=10&to_frame=20&limit=50"
                             "&branch=fork%20a&kinds=key%2Cjoystick";
    _caller->routes["GET " + path] = {200, body};
    Json::Value args;
    args["action"] = "inputs";
    args["from_frame"] = 10;
    args["to_frame"] = 20;
    args["limit"] = 50;
    args["branch"] = "fork a";
    args["input_kinds"] = "key,joystick";
    mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    ASSERT_NE(_caller->Last("GET", path), nullptr) << _caller->calls.back().path;
    EXPECT_NE(result.text.find("keyboard Q  12:300 .. 15:7"), std::string::npos) << result.text;

    Json::Value bare;
    bare["action"] = "inputs";
    _caller->routes["GET /api/v1/emulator/emu-1/ttd/inputs?text=true"] = {200, body};
    ASSERT_FALSE(RunTool(*_registry, "time_travel", bare, *_caller).isError);
    EXPECT_NE(_caller->Last("GET", "/api/v1/emulator/emu-1/ttd/inputs?text=true"), nullptr);
}

/// time_travel activity (TTD Studio G4): the range, the grid's size, the space and the kinds reach GET /ttd/activity
/// under the verb's names, with the text asked for; the answer is that text and the JSON as structured content
/// watches (TTD Studio G5): each watch_op goes to its route with the fields renamed to the REST body's
TEST_F(McpTools_Test, TimeTravel_WatchesMapsEachOpToItsRoute)
{
    Json::Value list;
    list["text"] = "0. lives  cpu:0x5C3A:1 dec values\n";
    list["count"] = 1;
    const std::string base = "/api/v1/emulator/emu-1/ttd/watches";
    _caller->routes["GET " + base] = {200, list};
    _caller->routes["POST " + base] = {201, list};
    _caller->routes["PATCH " + base + "/lives"] = {200, list};
    _caller->routes["DELETE " + base + "/lives"] = {200, list};
    _caller->routes["POST " + base + "/lives/move"] = {200, list};
    _caller->routes["PUT " + base] = {200, list};

    Json::Value args;
    args["action"] = "watches";
    mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("lives  cpu:0x5C3A:1"), std::string::npos) << result.text;
    EXPECT_NE(_caller->Last("GET", base), nullptr);

    args["watch_op"] = "add";
    args["name"] = "lives";
    args["addr"] = "0x5C3A";
    args["size"] = 1;
    args["watch_format"] = "hex";
    args["watch_view"] = "graph";
    result = RunTool(*_registry, "time_travel", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    const FakeApiCaller::RecordedCall* add = _caller->Last("POST", base);
    ASSERT_NE(add, nullptr);
    EXPECT_EQ(add->body["name"].asString(), "lives");
    EXPECT_EQ(add->body["address"].asString(), "0x5C3A");
    EXPECT_EQ(add->body["format"].asString(), "hex");
    EXPECT_EQ(add->body["view"].asString(), "graph");

    Json::Value update;
    update["action"] = "watches";
    update["watch_op"] = "update";
    update["name"] = "lives";
    update["rename"] = "men";
    ASSERT_FALSE(RunTool(*_registry, "time_travel", update, *_caller).isError);
    const FakeApiCaller::RecordedCall* patch = _caller->Last("PATCH", base + "/lives");
    ASSERT_NE(patch, nullptr);
    EXPECT_EQ(patch->body["new_name"].asString(), "men");

    Json::Value move;
    move["action"] = "watches";
    move["watch_op"] = "move";
    move["name"] = "lives";
    move["position"] = 0;
    ASSERT_FALSE(RunTool(*_registry, "time_travel", move, *_caller).isError);
    ASSERT_NE(_caller->Last("POST", base + "/lives/move"), nullptr);
    EXPECT_EQ(_caller->Last("POST", base + "/lives/move")->body["position"].asInt(), 0);

    Json::Value remove;
    remove["action"] = "watches";
    remove["watch_op"] = "remove";
    remove["name"] = "lives";
    ASSERT_FALSE(RunTool(*_registry, "time_travel", remove, *_caller).isError);
    EXPECT_TRUE(_caller->Saw("DELETE", base + "/lives"));

    Json::Value set;
    set["action"] = "watches";
    set["watch_op"] = "set";
    Json::Value entry;
    entry["name"] = "a";
    entry["address"] = 16384;
    set["watches"].append(entry);
    ASSERT_FALSE(RunTool(*_registry, "time_travel", set, *_caller).isError);
    const FakeApiCaller::RecordedCall* put = _caller->Last("PUT", base);
    ASSERT_NE(put, nullptr);
    ASSERT_EQ(put->body["watches"].size(), 1u);
    EXPECT_EQ(put->body["watches"][0]["name"].asString(), "a");

    Json::Value nameless;
    nameless["action"] = "watches";
    nameless["watch_op"] = "remove";
    EXPECT_TRUE(RunTool(*_registry, "time_travel", nameless, *_caller).isError);
}

TEST_F(McpTools_Test, TimeTravel_ActivityForwardsTheGridAndAnswersTheText)
{
    Json::Value body;
    body["text"] = "Memory activity 0..99, space ram: 8 band(s) x 50 column(s) of 2 frame(s)\nwritten: 1 band(s) active\n";
    body["rows"].append(Json::Value(Json::objectValue));
    const std::string path = "/api/v1/emulator/emu-1/ttd/activity?text=true&from_frame=0&to_frame=99&columns=50"
                             "&page_rows=8&space=ram&kinds=written%2Cread";
    _caller->routes["GET " + path] = {200, body};
    Json::Value args;
    args["action"] = "activity";
    args["from_frame"] = 0;
    args["to_frame"] = 99;
    args["columns"] = 50;
    args["page_rows"] = 8;
    args["space"] = "ram";
    args["activity_kinds"] = "written,read";
    mcp::ToolResult result = RunTool(*_registry, "time_travel", args, *_caller);
    ASSERT_FALSE(result.isError) << result.text;
    ASSERT_NE(_caller->Last("GET", path), nullptr) << _caller->calls.back().path;
    EXPECT_NE(result.text.find("written: 1 band(s) active"), std::string::npos) << result.text;

    Json::Value bare;
    bare["action"] = "activity";
    _caller->routes["GET /api/v1/emulator/emu-1/ttd/activity?text=true"] = {200, body};
    ASSERT_FALSE(RunTool(*_registry, "time_travel", bare, *_caller).isError);
    EXPECT_NE(_caller->Last("GET", "/api/v1/emulator/emu-1/ttd/activity?text=true"), nullptr);
}
