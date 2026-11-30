/// @file mcp-debugtools_test.cpp
/// @brief The MCP side of the debug tools' plane gaps: control_execution's breakpoint selections, groups, notes,
/// keyboard breakpoints and set_register; analyze_performance's profiler / gs_trace / aylog / pchist / analyzers and
/// the gs_porttrace route. A synchronous fake caller records every WebAPI call, so each test asserts the route and the
/// body an action sends.

#include <gtest/gtest.h>

#include <json/json.h>

#include <map>
#include <memory>
#include <string>
#include <vector>

#include "common/statenode_json.h"
#include "debugger/breakpoints/eventkinds.h"
#include "debugger/callbacks/callbackcontrol.h"
#include "mcp-tool-utils.h"
#include "mcp-tools.h"

namespace
{

class FakeCaller : public mcp::IApiCaller
{
public:
    struct RecordedCall
    {
        std::string method;
        std::string path;
        Json::Value body;
    };

    std::map<std::string, std::pair<int, Json::Value>> routes;
    std::vector<RecordedCall> calls;

    void Call(const std::string& method, const std::string& path, const Json::Value* body, ApiCallback callback) override
    {
        calls.push_back({method, path, body ? *body : Json::Value()});
        auto it = routes.find(method + " " + path);
        if (it != routes.end())
            callback(it->second.first, it->second.second);
        else
            callback(200, Json::Value(Json::objectValue));
    }

    void CallRaw(const std::string& method, const std::string& path, const std::vector<uint8_t>&,
                 const std::map<std::string, std::string>&, ApiCallback callback) override
    {
        Call(method, path, nullptr, std::move(callback));
    }

    const RecordedCall* Last(const std::string& method, const std::string& path) const
    {
        for (auto it = calls.rbegin(); it != calls.rend(); ++it)
            if (it->method == method && it->path == path)
                return &*it;
        return nullptr;
    }
};

class McpDebugTools_Test : public ::testing::Test
{
protected:
    void SetUp() override
    {
        _caller = std::make_shared<FakeCaller>();
        _registry = mcp::BuildFullRegistry(_caller);
        Json::Value emulator;
        emulator["id"] = "emu-1";
        emulator["state"] = "paused";
        Json::Value list;
        list["emulators"].append(emulator);
        _caller->routes["GET /api/v1/emulator"] = {200, list};
    }

    mcp::ToolResult Run(const std::string& tool, const Json::Value& args)
    {
        const mcp::ToolDefinition* definition = _registry->Find(tool);
        if (definition == nullptr)
            return mcp::ToolResult::Error("no tool " + tool);
        mcp::ToolResult result;
        definition->handler(args, *_caller, [&result](mcp::ToolResult value) { result = std::move(value); },
                            [](double, double, const std::string&) {});
        return result;
    }

    std::shared_ptr<FakeCaller> _caller;
    std::unique_ptr<mcp::ToolRegistry> _registry;
};

}  // namespace

TEST_F(McpDebugTools_Test, ControlExecution_SelectionsGoToTheBulkRoutes)
{
    Json::Value args;
    args["action"] = "bp_disable";
    args["select"] = "group:loop";
    ASSERT_FALSE(Run("control_execution", args).isError);
    const FakeCaller::RecordedCall* put = _caller->Last("PUT", "/api/v1/emulator/emu-1/breakpoints/active");
    ASSERT_NE(put, nullptr);
    EXPECT_EQ(put->body["select"].asString(), "group:loop");
    EXPECT_FALSE(put->body["active"].asBool());

    Json::Value toggle;
    toggle["action"] = "bp_toggle";
    ASSERT_FALSE(Run("control_execution", toggle).isError);
    put = _caller->Last("PUT", "/api/v1/emulator/emu-1/breakpoints/active");
    ASSERT_NE(put, nullptr);
    EXPECT_EQ(put->body["select"].asString(), "all") << "bp_toggle without a selection toggles all";
    EXPECT_EQ(put->body["active"].asString(), "toggle");

    Json::Value remove;
    remove["action"] = "bp_remove";
    remove["select"] = "nextreg";
    ASSERT_FALSE(Run("control_execution", remove).isError);
    const FakeCaller::RecordedCall* post = _caller->Last("POST", "/api/v1/emulator/emu-1/breakpoints/remove");
    ASSERT_NE(post, nullptr);
    EXPECT_EQ(post->body["select"].asString(), "nextreg");

    Json::Value byId;
    byId["action"] = "bp_enable";
    byId["bp_id"] = "3";
    ASSERT_FALSE(Run("control_execution", byId).isError);
    EXPECT_NE(_caller->Last("PUT", "/api/v1/emulator/emu-1/breakpoints/3/enable"), nullptr) << "an id keeps its route";
}

TEST_F(McpDebugTools_Test, ControlExecution_GroupsNotesAndKeyboard)
{
    Json::Value groups;
    groups["groups"][0]["name"] = "loop";
    groups["groups"][0]["total"] = 2;
    groups["groups"][0]["active"] = 1;
    _caller->routes["GET /api/v1/emulator/emu-1/breakpoints/groups"] = {200, groups};
    Json::Value args;
    args["action"] = "bp_groups";
    const mcp::ToolResult listed = Run("control_execution", args);
    ASSERT_FALSE(listed.isError);
    EXPECT_NE(listed.text.find("loop: 1 of 2 on"), std::string::npos) << listed.text;

    Json::Value group;
    group["action"] = "bp_group_set";
    group["bp_id"] = "4";
    group["group"] = "loop";
    ASSERT_FALSE(Run("control_execution", group).isError);
    const FakeCaller::RecordedCall* put = _caller->Last("PUT", "/api/v1/emulator/emu-1/breakpoints/4/group");
    ASSERT_NE(put, nullptr);
    EXPECT_EQ(put->body["group"].asString(), "loop");

    Json::Value note;
    note["action"] = "bp_note";
    note["bp_id"] = "4";
    EXPECT_TRUE(Run("control_execution", note).isError) << "bp_note needs a note";

    Json::Value key;
    key["action"] = "bp_add";
    key["type"] = "keyboard";
    key["key"] = "space";
    key["on"] = "release";
    ASSERT_FALSE(Run("control_execution", key).isError) << "a keyboard breakpoint needs no address";
    const FakeCaller::RecordedCall* add = _caller->Last("POST", "/api/v1/emulator/emu-1/breakpoints");
    ASSERT_NE(add, nullptr);
    EXPECT_EQ(add->body["type"].asString(), "keyboard");
    EXPECT_EQ(add->body["key"].asString(), "space");
    EXPECT_EQ(add->body["on"].asString(), "release");
}

TEST_F(McpDebugTools_Test, ControlExecution_BreakpointImportExportGoToTheirRoutes)
{
    const std::string base = "/api/v1/emulator/emu-1/breakpoints";
    Json::Value document;
    document["format"] = "unreal-ng-breakpoints";
    document["version"] = 1;
    document["breakpoints"][0]["cpu"] = "main";
    document["breakpoints"][0]["type"] = "memory";
    _caller->routes["POST " + base + "/export"] = {200, document};
    Json::Value imported;
    imported["ok"] = true;
    imported["imported"] = 1;
    imported["ids"][0]["cpu"] = "gs";
    imported["ids"][0]["id"] = 7;
    _caller->routes["POST " + base + "/import"] = {200, imported};

    const struct
    {
        const char* action;
        const char* key;    // the argument the case adds
        const char* value;
        const char* route;  // POST base + route
        const char* text;   // in the answer's text
    } cases[] = {
        {"bp_export", "select", "group:loop", "/export", "\"unreal-ng-breakpoints\""},
        {"bp_export", "cpu", "gs", "/export", "1 breakpoint(s)"},
        {"bp_import", "document", "", "/import", "Imported 1 breakpoint(s) on emu-1: gs:#7"},
        {"bp_import", "path", "/tmp/bps.json", "/import", "gs:#7"},
    };
    for (const auto& c : cases)
    {
        Json::Value args;
        args["action"] = c.action;
        args[c.key] = std::string(c.key) == "document" ? document : Json::Value(c.value);
        const mcp::ToolResult result = Run("control_execution", args);
        ASSERT_FALSE(result.isError) << c.action << " " << c.key << ": " << result.text;
        EXPECT_NE(result.text.find(c.text), std::string::npos) << result.text;
        const FakeCaller::RecordedCall* call = _caller->Last("POST", base + c.route);
        ASSERT_NE(call, nullptr) << c.action;
        if (std::string(c.key) == "document")
            EXPECT_EQ(call->body["document"]["format"].asString(), "unreal-ng-breakpoints");
        else
            EXPECT_EQ(call->body[c.key].asString(), c.value);
    }

    Json::Value none;
    none["action"] = "bp_import";
    EXPECT_TRUE(Run("control_execution", none).isError) << "bp_import needs a document or a path";

    // A refusal names every refused entry in the text
    Json::Value refused;
    refused["ok"] = false;
    refused["error"] = "Bad Request";
    refused["message"] = "1 of 2 entries refused, nothing imported";
    refused["code"] = "cpu_unavailable";
    refused["errors"][0]["index"] = 1;
    refused["errors"][0]["code"] = "cpu_unavailable";
    refused["errors"][0]["message"] = "cpu ms not available";
    _caller->routes["POST " + base + "/import"] = {404, refused};
    Json::Value args;
    args["action"] = "bp_import";
    args["document"] = document;
    const mcp::ToolResult failed = Run("control_execution", args);
    EXPECT_TRUE(failed.isError);
    EXPECT_NE(failed.text.find("entry 1: cpu ms not available (code: cpu_unavailable)"), std::string::npos)
        << failed.text;
    EXPECT_EQ(failed.structured["code"].asString(), "cpu_unavailable");
}

TEST_F(McpDebugTools_Test, ControlExecution_SetRegisterPutsTheValue)
{
    Json::Value args;
    args["action"] = "set_register";
    args["name"] = "pc";
    args["value"] = "0x8000";
    ASSERT_FALSE(Run("control_execution", args).isError);
    const FakeCaller::RecordedCall* put = _caller->Last("PUT", "/api/v1/emulator/emu-1/registers/pc");
    ASSERT_NE(put, nullptr);
    EXPECT_EQ(put->body["value"].asString(), "0x8000");

    Json::Value missing;
    missing["action"] = "set_register";
    missing["name"] = "pc";
    EXPECT_TRUE(Run("control_execution", missing).isError);
}

TEST_F(McpDebugTools_Test, AnalyzePerformance_ProfilersTracesAnalyzers)
{
    Json::Value args;
    args["action"] = "profiler";
    args["profiler"] = "opcode";
    args["op"] = "pause";
    ASSERT_FALSE(Run("analyze_performance", args).isError);
    EXPECT_NE(_caller->Last("POST", "/api/v1/emulator/emu-1/profiler/opcode/pause"), nullptr);

    args["profiler"] = "all";
    args["op"] = "status";
    ASSERT_FALSE(Run("analyze_performance", args).isError);
    EXPECT_NE(_caller->Last("GET", "/api/v1/emulator/emu-1/profiler/status"), nullptr);

    args["op"] = "jump";
    EXPECT_TRUE(Run("analyze_performance", args).isError);

    Json::Value gs;
    gs["action"] = "gs_trace";
    gs["op"] = "clear";
    ASSERT_FALSE(Run("analyze_performance", gs).isError);
    const FakeCaller::RecordedCall* control = _caller->Last("POST", "/api/v1/emulator/emu-1/control/audio/gs/porttrace");
    ASSERT_NE(control, nullptr);
    EXPECT_EQ(control->body["action"].asString(), "clear");

    Json::Value ay;
    ay["action"] = "aylog";
    ay["op"] = "start";
    ay["capacity"] = 4096;
    ASSERT_FALSE(Run("analyze_performance", ay).isError);
    const FakeCaller::RecordedCall* log = _caller->Last("POST", "/api/v1/emulator/emu-1/ay/log");
    ASSERT_NE(log, nullptr);
    EXPECT_EQ(log->body["action"].asString(), "start");
    EXPECT_EQ(log->body["capacity"].asInt(), 4096);

    Json::Value pc;
    pc["action"] = "pchist";
    pc["op"] = "on";
    ASSERT_FALSE(Run("analyze_performance", pc).isError);
    const FakeCaller::RecordedCall* arm = _caller->Last("POST", "/api/v1/emulator/emu-1/debug/pchist");
    ASSERT_NE(arm, nullptr);
    EXPECT_TRUE(arm->body["enabled"].asBool());

    Json::Value analyzer;
    analyzer["action"] = "analyzers";
    analyzer["op"] = "enable";
    analyzer["name"] = "trdos";
    ASSERT_FALSE(Run("analyze_performance", analyzer).isError);
    const FakeCaller::RecordedCall* enable = _caller->Last("PUT", "/api/v1/emulator/emu-1/analyzer/trdos");
    ASSERT_NE(enable, nullptr);
    EXPECT_TRUE(enable->body["enabled"].asBool());
    analyzer.removeMember("name");
    EXPECT_TRUE(Run("analyze_performance", analyzer).isError) << "enable needs a name";
}

TEST_F(McpDebugTools_Test, AnalyzePerformance_GsPortTraceControlsThroughTheControlRoute)
{
    Json::Value args;
    args["action"] = "gs_porttrace";
    args["frames"] = 1;
    Run("analyze_performance", args);
    // It used to POST to the GET-only /state/audio/gs/porttrace: the start failed
    EXPECT_NE(_caller->Last("POST", "/api/v1/emulator/emu-1/control/audio/gs/porttrace"), nullptr);
    EXPECT_EQ(_caller->Last("POST", "/api/v1/emulator/emu-1/state/audio/gs/porttrace"), nullptr);
}

/// porttrace filter: set before the capture starts (a preset name or the rules), named in the text with the events;
/// a refused rule stops the action before anything is recorded
TEST_F(McpDebugTools_Test, AnalyzePerformance_PortTraceSetsItsFilterBeforeTheCapture)
{
    const std::string base = "/api/v1/emulator/emu-1/profiler/porttrace";
    Json::Value filterAnswer;
    filterAnswer["filter"] = "include: [device=AY_FFFD AND dir=OUT]";
    _caller->routes["POST " + base + "/filter"] = {200, filterAnswer};
    Json::Value event;
    event["frame"] = 7;
    event["pc"] = "0x8010";
    event["direction"] = "OUT";
    event["raw_port"] = "0xFFFD";
    event["value"] = "0x07";
    event["device"] = "AY_FFFD";
    Json::Value events;
    events["events"].append(event);
    _caller->routes["GET " + base + "/events?limit=32"] = {200, events};

    Json::Value args;
    args["action"] = "porttrace";
    args["frames"] = 1;
    args["filter"]["include"][0]["device"] = "AY_FFFD";
    args["filter"]["include"][0]["direction"] = "out";
    const mcp::ToolResult result = Run("analyze_performance", args);
    ASSERT_FALSE(result.isError) << result.text;
    const FakeCaller::RecordedCall* set = _caller->Last("POST", base + "/filter");
    ASSERT_NE(set, nullptr);
    EXPECT_EQ(set->body["include"][0]["device"].asString(), "AY_FFFD");
    EXPECT_NE(_caller->Last("POST", base + "/start"), nullptr);
    EXPECT_NE(result.text.find("Filter: include: [device=AY_FFFD AND dir=OUT]"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("frame 7 pc 0x8010 OUT 0xFFFD = 0x07 AY_FFFD"), std::string::npos) << result.text;

    // A preset by its name
    args["filter"] = "outs-only";
    ASSERT_FALSE(Run("analyze_performance", args).isError);
    EXPECT_EQ(_caller->Last("POST", base + "/filter")->body["preset"].asString(), "outs-only");

    // Refused: no capture
    _caller->calls.clear();
    Json::Value refusal;
    refusal["message"] = "Unknown device: AY";
    _caller->routes["POST " + base + "/filter"] = {400, refusal};
    const mcp::ToolResult refused = Run("analyze_performance", args);
    EXPECT_TRUE(refused.isError);
    EXPECT_NE(refused.text.find("Unknown device: AY"), std::string::npos) << refused.text;
    EXPECT_EQ(_caller->Last("POST", base + "/start"), nullptr);
}

/// analysis: one tool, the action picks the route; the core answer's text is the tool's text (content[] carries it)
TEST_F(McpDebugTools_Test, Analysis_ActionsGoToTheirRoutesAndCarryTheText)
{
    Json::Value explainBody;
    explainBody["text"] = "$80BC [RAM 2]: OpcodeFetch\n  frames 1..2";
    explainBody["kinds"].append("OpcodeFetch");
    _caller->routes["GET /api/v1/emulator/emu-1/analysis/explain?address=%2480BC&page=ram%3A1"] = {200, explainBody};

    Json::Value args;
    args["action"] = "explain";
    args["address"] = "$80BC";
    args["page"] = "ram:1";
    mcp::ToolResult result = Run("analysis", args);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("OpcodeFetch\n  frames 1..2"), std::string::npos) << result.text;
    EXPECT_EQ(result.structured["kinds"][0].asString(), "OpcodeFetch");

    args = Json::Value();
    args["action"] = "explain";
    args["address"] = 32956;  // an integer works too
    Run("analysis", args);
    EXPECT_NE(_caller->Last("GET", "/api/v1/emulator/emu-1/analysis/explain?address=32956"), nullptr);

    args = Json::Value();
    args["action"] = "start";
    args["level"] = "facts";
    args["mode"] = "physical";
    ASSERT_FALSE(Run("analysis", args).isError);
    const FakeCaller::RecordedCall* start = _caller->Last("POST", "/api/v1/emulator/emu-1/analysis/start");
    ASSERT_NE(start, nullptr);
    EXPECT_EQ(start->body["level"].asString(), "facts");
    EXPECT_EQ(start->body["mode"].asString(), "physical");

    args = Json::Value();
    args["action"] = "status";
    ASSERT_FALSE(Run("analysis", args).isError);
    EXPECT_NE(_caller->Last("GET", "/api/v1/emulator/emu-1/analysis/status"), nullptr);
    args["action"] = "stop";
    ASSERT_FALSE(Run("analysis", args).isError);
    EXPECT_NE(_caller->Last("POST", "/api/v1/emulator/emu-1/analysis/stop"), nullptr);
}

/// analysis build / cancel / explain what=routine (P2): the long build waits 20 s by default, record goes to start
TEST_F(McpDebugTools_Test, Analysis_BuildCancelAndRoutineExplainGoToTheirRoutes)
{
    Json::Value buildBody;
    buildBody["job"] = 3;
    buildBody["state"] = "done";
    buildBody["text"] = "L1 build job 3: replaying 50 recorded frames on an analysis instance; done";
    _caller->routes["POST /api/v1/emulator/emu-1/analysis/build"] = {200, buildBody};

    Json::Value args;
    args["action"] = "start";
    args["record"] = true;
    ASSERT_FALSE(Run("analysis", args).isError);
    const FakeCaller::RecordedCall* start = _caller->Last("POST", "/api/v1/emulator/emu-1/analysis/start");
    ASSERT_NE(start, nullptr);
    EXPECT_TRUE(start->body["record"].asBool());

    args = Json::Value();
    args["action"] = "build";
    args["frames"] = 100;
    mcp::ToolResult result = Run("analysis", args);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("L1 build job 3"), std::string::npos) << result.text;
    const FakeCaller::RecordedCall* build = _caller->Last("POST", "/api/v1/emulator/emu-1/analysis/build");
    ASSERT_NE(build, nullptr);
    EXPECT_EQ(build->body["frames"].asUInt64(), 100u);
    EXPECT_EQ(build->body["wait"].asUInt64(), 20000u) << "one call answers the result";

    args = Json::Value();
    args["action"] = "cancel";
    Run("analysis", args);
    EXPECT_NE(_caller->Last("POST", "/api/v1/emulator/emu-1/analysis/cancel"), nullptr);

    args = Json::Value();
    args["action"] = "explain";
    args["address"] = "$8000";
    args["what"] = "routine";
    Run("analysis", args);
    EXPECT_NE(_caller->Last("GET", "/api/v1/emulator/emu-1/analysis/explain?address=%248000&what=routine"), nullptr);
}

/// analysis trace: the window and the file go to POST /analysis/trace as they are; the answer's text is the tool's
TEST_F(McpDebugTools_Test, Analysis_TraceGoesToItsRouteWithTheWindow)
{
    Json::Value traceBody;
    traceBody["instructions"] = 4211;
    traceBody["text"] = "access trace 1001:5336 .. 1001:45336: 4211 instructions, 15820 bus cycles";
    _caller->routes["POST /api/v1/emulator/emu-1/analysis/trace"] = {200, traceBody};

    Json::Value args;
    args["action"] = "trace";
    args["path"] = "/tmp/pass.uatr";
    args["from_frame"] = 1001;
    args["from_tinframe"] = 5336;
    args["to_frame"] = 1001;
    args["to_tinframe"] = 45336;
    args["max_cycles"] = 100000;
    mcp::ToolResult result = Run("analysis", args);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("4211 instructions"), std::string::npos) << result.text;
    const FakeCaller::RecordedCall* trace = _caller->Last("POST", "/api/v1/emulator/emu-1/analysis/trace");
    ASSERT_NE(trace, nullptr);
    EXPECT_EQ(trace->body["path"].asString(), "/tmp/pass.uatr");
    EXPECT_EQ(trace->body["from_frame"].asUInt64(), 1001u);
    EXPECT_EQ(trace->body["from_tinframe"].asUInt64(), 5336u);
    EXPECT_EQ(trace->body["to_frame"].asUInt64(), 1001u);
    EXPECT_EQ(trace->body["to_tinframe"].asUInt64(), 45336u);
    EXPECT_EQ(trace->body["max_cycles"].asUInt64(), 100000u);
    EXPECT_FALSE(trace->body.isMember("action")) << "only the route's options";
}

/// analysis query / export (P3): the query's options go into the URL, the export's into the body; export needs a format
TEST_F(McpDebugTools_Test, Analysis_QueryAndExportGoToTheirRoutes)
{
    Json::Value queryBody;
    queryBody["count"] = 1;
    queryBody["text"] = "8000-80FF code           code-map       1000 observed";
    _caller->routes["GET /api/v1/emulator/emu-1/analysis/query?kind=code&range=8000-80FF&limit=5"] = {200, queryBody};

    Json::Value args;
    args["action"] = "query";
    args["kind"] = "code";
    args["range"] = "8000-80FF";
    args["limit"] = 5;
    mcp::ToolResult result = Run("analysis", args);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("code-map"), std::string::npos) << result.text;

    args = Json::Value();
    args["action"] = "query";
    Run("analysis", args);
    EXPECT_NE(_caller->Last("GET", "/api/v1/emulator/emu-1/analysis/query"), nullptr);

    args = Json::Value();
    args["action"] = "export";
    args["format"] = "skool";
    args["path"] = "/tmp/x.skool";
    args["ranges"] = "8000-FFFF";
    args["width"] = 16;
    ASSERT_FALSE(Run("analysis", args).isError);
    const FakeCaller::RecordedCall* exported = _caller->Last("POST", "/api/v1/emulator/emu-1/analysis/export");
    ASSERT_NE(exported, nullptr);
    EXPECT_EQ(exported->body["format"].asString(), "skool");
    EXPECT_EQ(exported->body["path"].asString(), "/tmp/x.skool");
    EXPECT_EQ(exported->body["ranges"].asString(), "8000-FFFF");
    EXPECT_EQ(exported->body["width"].asUInt64(), 16u);

    args = Json::Value();
    args["action"] = "export";
    EXPECT_TRUE(Run("analysis", args).isError) << "export needs a format";
}

/// analysis gallery (P4): the options go into the body; the PNG comes back as an image content block, not as base64
/// in the structured answer
TEST_F(McpDebugTools_Test, Analysis_GalleryAnswersAnImage)
{
    Json::Value galleryBody;
    galleryBody["png"] = "iVBORw0KGgo=";
    galleryBody["width"] = 70;
    galleryBody["text"] = "L2 gallery $8200-$82FF sprite 16x16x8: 8 frames, 290x70 PNG, 400 bytes";
    _caller->routes["POST /api/v1/emulator/emu-1/analysis/gallery"] = {200, galleryBody};

    Json::Value args;
    args["action"] = "gallery";
    args["address"] = "$8200";
    args["scale"] = 4;
    args["kind"] = "sprite";
    const mcp::ToolResult result = Run("analysis", args);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("16x16x8"), std::string::npos) << result.text;
    EXPECT_EQ(result.imageData, "iVBORw0KGgo=");
    EXPECT_EQ(result.imageMimeType, "image/png");
    EXPECT_EQ(result.structured["png"].asString().find("iVBOR"), std::string::npos);
    const FakeCaller::RecordedCall* gallery = _caller->Last("POST", "/api/v1/emulator/emu-1/analysis/gallery");
    ASSERT_NE(gallery, nullptr);
    EXPECT_EQ(gallery->body["address"].asString(), "$8200");
    EXPECT_EQ(gallery->body["scale"].asUInt64(), 4u);
    EXPECT_EQ(gallery->body["kind"].asString(), "sprite");

    // The list: no image
    galleryBody = Json::Value();
    galleryBody["count"] = 2;
    galleryBody["text"] = "L2 gallery: 2 graphics regions";
    _caller->routes["POST /api/v1/emulator/emu-1/analysis/gallery"] = {200, galleryBody};
    args = Json::Value();
    args["action"] = "gallery";
    const mcp::ToolResult list = Run("analysis", args);
    ASSERT_FALSE(list.isError) << list.text;
    EXPECT_TRUE(list.imageData.empty());
    EXPECT_NE(list.text.find("2 graphics regions"), std::string::npos) << list.text;
}

/// analysis L3 (P5): findings, review, experiment, cover go to their POST routes with every option as given; an
/// experiment spec object reaches the body as an object (the WebAPI serializes it for the core)
TEST_F(McpDebugTools_Test, Analysis_ReviewActionsForwardTheirOptions)
{
    // The dispatcher refuses an argument the schema does not name: every option the L3 actions forward is in it
    const mcp::ToolDefinition* definition = _registry->Find("analysis");
    ASSERT_NE(definition, nullptr);
    for (const char* name : {"op", "id", "verdict", "label", "title", "comment", "by", "experiment", "status", "claim",
                             "evidence", "spec", "finding", "parallel", "budget", "per_branch", "names", "reason",
                             "offset", "kind"})
        EXPECT_TRUE(definition->inputSchema["properties"].isMember(name)) << name;

    Json::Value reviewBody;
    reviewBody["text"] = "L3 review F7 (bug): ...";
    _caller->routes["POST /api/v1/emulator/emu-1/analysis/review"] = {200, reviewBody};
    Json::Value args;
    args["action"] = "review";
    args["op"] = "resolve";
    args["id"] = "F7";
    args["verdict"] = "ok";
    args["label"] = "MainLoop";
    args["experiment"]["frames"] = 2;
    const mcp::ToolResult review = Run("analysis", args);
    ASSERT_FALSE(review.isError) << review.text;
    EXPECT_NE(review.text.find("L3 review F7"), std::string::npos) << review.text;
    const FakeCaller::RecordedCall* resolved = _caller->Last("POST", "/api/v1/emulator/emu-1/analysis/review");
    ASSERT_NE(resolved, nullptr);
    EXPECT_EQ(resolved->body["op"].asString(), "resolve");
    EXPECT_EQ(resolved->body["id"].asString(), "F7");
    EXPECT_EQ(resolved->body["verdict"].asString(), "ok");
    EXPECT_EQ(resolved->body["label"].asString(), "MainLoop");
    EXPECT_TRUE(resolved->body["experiment"].isObject());

    // A naming batch's names (an object), the queue by reason and offset, a kind change
    args = Json::Value();
    args["action"] = "review";
    args["op"] = "resolve";
    args["id"] = "N3";
    args["names"]["$8068"] = "PlayerY";
    args["kind"] = "text";
    args["reason"] = "name";
    args["offset"] = 40;
    ASSERT_FALSE(Run("analysis", args).isError);
    resolved = _caller->Last("POST", "/api/v1/emulator/emu-1/analysis/review");
    ASSERT_NE(resolved, nullptr);
    EXPECT_EQ(resolved->body["names"]["$8068"].asString(), "PlayerY");
    EXPECT_EQ(resolved->body["kind"].asString(), "text");
    EXPECT_EQ(resolved->body["reason"].asString(), "name");
    EXPECT_EQ(resolved->body["offset"].asInt(), 40);

    args = Json::Value();
    args["action"] = "experiment";
    args["spec"]["poke"]["$8100"] = 5;
    args["spec"]["expect"]["screen"] = "changed";
    args["finding"] = "F3";
    args["parallel"] = 2;
    Run("analysis", args);
    const FakeCaller::RecordedCall* experiment = _caller->Last("POST", "/api/v1/emulator/emu-1/analysis/experiment");
    ASSERT_NE(experiment, nullptr);
    EXPECT_EQ(experiment->body["spec"]["poke"]["$8100"].asInt(), 5);
    EXPECT_EQ(experiment->body["finding"].asString(), "F3");
    EXPECT_EQ(experiment->body["parallel"].asInt(), 2);

    args = Json::Value();
    args["action"] = "experiment";
    EXPECT_TRUE(Run("analysis", args).isError) << "experiment needs a spec or a path";

    args = Json::Value();
    args["action"] = "findings";
    args["format"] = "markdown";
    args["kind"] = "bug";
    Run("analysis", args);
    const FakeCaller::RecordedCall* findings = _caller->Last("POST", "/api/v1/emulator/emu-1/analysis/findings");
    ASSERT_NE(findings, nullptr);
    EXPECT_EQ(findings->body["format"].asString(), "markdown");
    EXPECT_EQ(findings->body["kind"].asString(), "bug");

    args = Json::Value();
    args["action"] = "cover";
    args["budget"] = 16;
    args["per_branch"] = 4;
    Run("analysis", args);
    const FakeCaller::RecordedCall* cover = _caller->Last("POST", "/api/v1/emulator/emu-1/analysis/cover");
    ASSERT_NE(cover, nullptr);
    EXPECT_EQ(cover->body["budget"].asInt(), 16);
    EXPECT_EQ(cover->body["per_branch"].asInt(), 4);
}

TEST_F(McpDebugTools_Test, Analysis_RefusesWithoutAddressOrOnAnHttpError)
{
    Json::Value args;
    args["action"] = "explain";
    EXPECT_TRUE(Run("analysis", args).isError) << "explain needs an address";

    Json::Value conflict;
    conflict["error"] = "Conflict";
    conflict["message"] = "no access facts: the tracker level is counters";
    _caller->routes["GET /api/v1/emulator/emu-1/analysis/explain?address=0x8000"] = {409, conflict};
    args["address"] = "0x8000";
    const mcp::ToolResult result = Run("analysis", args);
    EXPECT_TRUE(result.isError);
    EXPECT_NE(result.text.find("409"), std::string::npos) << result.text;
}

TEST_F(McpDebugTools_Test, ControlExecution_ConditionsInTheArgumentsAndTheText)
{
    Json::Value added;
    added["id"] = 7;
    added["condition"] = "A == 7";
    _caller->routes["POST /api/v1/emulator/emu-1/breakpoints"] = {201, added};
    Json::Value feature;
    feature["enabled"] = true;
    _caller->routes["GET /api/v1/emulator/emu-1/feature/breakpoints"] = {200, feature};

    Json::Value add;
    add["action"] = "bp_add";
    add["address"] = "0x8000";
    add["condition"] = "a==7";
    add["condition_dialect"] = "c";
    const mcp::ToolResult result = Run("control_execution", add);
    ASSERT_FALSE(result.isError) << result.text;
    const FakeCaller::RecordedCall* post = _caller->Last("POST", "/api/v1/emulator/emu-1/breakpoints");
    ASSERT_NE(post, nullptr);
    EXPECT_EQ(post->body["condition"].asString(), "a==7");
    EXPECT_EQ(post->body["condition_dialect"].asString(), "c");
    EXPECT_NE(result.text.find("#7 if A == 7"), std::string::npos) << "the text shows the condition: " << result.text;

    Json::Value set;
    set["action"] = "bp_condition";
    set["bp_id"] = "7";
    EXPECT_TRUE(Run("control_execution", set).isError) << "bp_condition needs a condition";
    set["condition"] = "B == 0";
    Json::Value answer;
    answer["condition"] = "B == 0";
    _caller->routes["PUT /api/v1/emulator/emu-1/breakpoints/7/condition"] = {200, answer};
    const mcp::ToolResult changed = Run("control_execution", set);
    ASSERT_FALSE(changed.isError);
    EXPECT_EQ(_caller->Last("PUT", "/api/v1/emulator/emu-1/breakpoints/7/condition")->body["condition"].asString(),
              "B == 0");
    EXPECT_EQ(changed.text, "Condition set: B == 0");

    Json::Value bp;
    bp["id"] = 7;
    bp["type"] = "memory";
    bp["address"] = 0x8000;
    bp["execute"] = true;
    bp["active"] = true;
    bp["hit_count"] = 2;
    bp["match_count"] = 9;
    bp["condition"] = "B == 0";
    bp["condition_error"] = "no CPU (frame 3, PC #8000)";
    Json::Value list;
    list["breakpoints"].append(bp);
    _caller->routes["GET /api/v1/emulator/emu-1/breakpoints"] = {200, list};
    Json::Value ls;
    ls["action"] = "bp_list";
    const mcp::ToolResult listed = Run("control_execution", ls);
    EXPECT_NE(listed.text.find("hits 2 matched 9 if B == 0 [condition failed: no CPU"), std::string::npos)
        << listed.text;
}

/// The script callbacks' ops: the routes and bodies, and the text an agent sees is the CLI's (core callback_control)
TEST_F(McpDebugTools_Test, ControlExecution_CallbacksListAndManage)
{
    CallbackInfo tap;
    tap.id = 4;
    tap.owner = "lua";
    tap.label = "lives";
    tap.target = "tap write #5C78 if MDT < MDT@prev";
    tap.breakpointId = 12;
    tap.state = CallbackState::Suspended;
    tap.reason = "3 calls over 1000 us within 50 frames";
    tap.budgetUs = 1000;
    tap.ring = 256;
    tap.stats.hits = 9;
    tap.stats.calls = 9;
    tap.stats.overruns = 3;
    tap.stats.maxUs = 1800;
    tap.stats.lastOverrunFrame = 77;
    tap.stats.lastOverrunUs = 1800;
    CallbackInfo event;
    event.id = 5;
    event.trigger = CallbackTrigger::GameEvent;
    event.owner = "python";
    event.target = "event died";
    event.event = "died";
    const StateNode report = callback_control::ListNode({tap, event});
    _caller->routes["GET /api/v1/emulator/emu-1/callbacks"] = {200, StateNodeToJson(report)};

    Json::Value args;
    args["action"] = "callbacks";
    const mcp::ToolResult listed = Run("control_execution", args);
    ASSERT_FALSE(listed.isError) << listed.text;
    EXPECT_EQ(listed.text, callback_control::FormatList(report)) << "the same text as the CLI's callback list";
    EXPECT_NE(listed.text.find("#4 tap write #5C78 if MDT < MDT@prev (lua \"lives\") suspended"), std::string::npos)
        << listed.text;
    EXPECT_NE(listed.text.find("last overrun 1800 us at frame 77; reason: 3 calls over 1000 us"), std::string::npos)
        << listed.text;
    EXPECT_EQ(listed.structured["callbacks"].size(), 2u);

    _caller->routes["GET /api/v1/emulator/emu-1/callbacks"] = {200, StateNodeToJson(callback_control::ListNode({}))};
    EXPECT_NE(Run("control_execution", args).text.find("Script callbacks: 0 (a Lua or Python script registers them"),
              std::string::npos);

    Json::Value resume;
    resume["action"] = "callback_resume";
    EXPECT_TRUE(Run("control_execution", resume).isError) << "callback_resume needs callback_id";
    resume["callback_id"] = 4;
    tap.state = CallbackState::Active;
    tap.reason.clear();
    Json::Value answer;
    answer["status"] = "success";
    answer["message"] = "Callback 4 resumed";
    answer["callback"] = StateNodeToJson(callback_control::InfoNode(tap));
    _caller->routes["POST /api/v1/emulator/emu-1/callbacks/4/resume"] = {200, answer};
    const mcp::ToolResult resumed = Run("control_execution", resume);
    ASSERT_FALSE(resumed.isError);
    EXPECT_EQ(resumed.text.rfind("Callback 4 resumed: #4 tap write #5C78", 0), 0u) << resumed.text;
    EXPECT_NE(resumed.text.find(" active, "), std::string::npos) << resumed.text;

    Json::Value policy;
    policy["action"] = "callback_policy";
    policy["callback_id"] = 4;
    EXPECT_TRUE(Run("control_execution", policy).isError) << "callback_policy needs a policy";
    policy["policy"] = "ignore";
    ASSERT_FALSE(Run("control_execution", policy).isError);
    const FakeCaller::RecordedCall* put = _caller->Last("PUT", "/api/v1/emulator/emu-1/callbacks/4/policy");
    ASSERT_NE(put, nullptr);
    EXPECT_EQ(put->body["policy"].asString(), "ignore");

    Json::Value remove;
    remove["action"] = "callback_remove";
    remove["callback_id"] = 4;
    Json::Value removed;
    removed["status"] = "success";
    removed["message"] = "Callback 4 removed";
    removed["id"] = 4;
    removed["removed"] = true;
    _caller->routes["DELETE /api/v1/emulator/emu-1/callbacks/4"] = {200, removed};
    const mcp::ToolResult gone = Run("control_execution", remove);
    ASSERT_FALSE(gone.isError);
    EXPECT_EQ(gone.text, "Callback 4 removed");

    Json::Value missing;
    missing["error"] = "Not Found";
    missing["message"] = "No callback 9";
    _caller->routes["DELETE /api/v1/emulator/emu-1/callbacks/9"] = {404, missing};
    remove["callback_id"] = 9;
    const mcp::ToolResult refused = Run("control_execution", remove);
    EXPECT_TRUE(refused.isError);
    EXPECT_NE(refused.text.find("No callback 9"), std::string::npos) << refused.text;
}

/// The sound card CPU (cpuview.h) through MCP: inspect_state's cpu goes to the register, memory, code, map and
/// breakpoint routes (not to the machine's banks), and a card CPU that is not there is said, not hidden
TEST_F(McpDebugTools_Test, InspectState_CpuGoesToTheCardRoutes)
{
    Json::Value registers;
    registers["cpu"] = "gs";
    registers["special"]["pc"] = 0x0123;
    _caller->routes["GET /api/v1/emulator/emu-1/registers?cpu=gs"] = {200, registers};
    Json::Value windows;
    windows["cpu"] = "gs";
    Json::Value window;
    window["start"] = 0x4000;
    window["kind"] = "ram";
    window["page"] = 1;
    windows["windows"].append(window);
    _caller->routes["GET /api/v1/emulator/emu-1/memory/map?view=address&min_run=64&max_blocks=48&cpu=gs"] = {200, windows};

    Json::Value args;
    args["aspects"].append("registers");
    args["aspects"].append("memory_map");
    args["aspects"].append("disasm");
    args["aspects"].append("memory_banks");
    args["cpu"] = "gs";
    const mcp::ToolResult result = Run("inspect_state", args);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("[registers] cpu gs:"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("the CPU's windows"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("ram page 1"), std::string::npos) << result.text;
    EXPECT_NE(_caller->Last("GET", "/api/v1/emulator/emu-1/disasm?count=8&cpu=gs"), nullptr);
    EXPECT_NE(_caller->Last("GET", "/api/v1/emulator/emu-1/memory/info?cpu=gs"), nullptr) << "the card CPU's banks";
    EXPECT_EQ(_caller->Last("GET", "/api/v1/emulator/emu-1/state/memory"), nullptr);

    Json::Value missing;
    missing["message"] = "cpu ms not available: no card with a CPU in its slot";
    _caller->routes["GET /api/v1/emulator/emu-1/registers?cpu=ms"] = {404, missing};
    Json::Value absent;
    absent["aspects"].append("registers");
    absent["cpu"] = "ms";
    const mcp::ToolResult refused = Run("inspect_state", absent);
    EXPECT_NE(refused.text.find("[registers] unavailable: cpu ms not available"), std::string::npos) << refused.text;
}

TEST_F(McpDebugTools_Test, CardCpu_SetRegisterAndMemoryAccessNameTheCpu)
{
    Json::Value args;
    args["action"] = "set_register";
    args["name"] = "a";
    args["value"] = 16;
    args["cpu"] = "gs";
    ASSERT_FALSE(Run("control_execution", args).isError);
    EXPECT_NE(_caller->Last("PUT", "/api/v1/emulator/emu-1/registers/a?cpu=gs"), nullptr);
    EXPECT_NE(_caller->Last("GET", "/api/v1/emulator/emu-1/registers?cpu=gs"), nullptr) << "the readback is the card's";

    Json::Value read;
    read["action"] = "read";
    read["space"] = "gs";
    read["offset"] = "0x4000";
    read["length"] = 4;
    const mcp::ToolResult readResult = Run("memory_access", read);
    ASSERT_FALSE(readResult.isError) << readResult.text;
    bool sawCardRead = false;
    for (const FakeCaller::RecordedCall& call : _caller->calls)
        sawCardRead |= call.method == "GET" && call.path.find("/memory/read/") != std::string::npos &&
                       call.path.find("&cpu=gs") != std::string::npos;
    EXPECT_TRUE(sawCardRead);
    EXPECT_NE(readResult.text.find("the gs CPU's view"), std::string::npos) << readResult.text;

    Json::Value write;
    write["action"] = "write";
    write["space"] = "gs";
    write["offset"] = "0x4000";
    write["hex"] = "0102";
    const mcp::ToolResult written = Run("memory_access", write);
    ASSERT_FALSE(written.isError) << written.text;
    const FakeCaller::RecordedCall* post = _caller->Last("POST", "/api/v1/emulator/emu-1/memory/write");
    ASSERT_NE(post, nullptr);
    EXPECT_EQ(post->body["cpu"].asString(), "gs");
    EXPECT_NE(written.text.find("into the gs CPU's view."), std::string::npos) << written.text;

    Json::Value kept;
    kept["bytes_written"] = 1;
    _caller->routes["POST /api/v1/emulator/emu-1/memory/write"] = {200, kept};
    const mcp::ToolResult partial = Run("memory_access", write);
    EXPECT_NE(partial.text.find("Wrote 1 bytes into the gs CPU's view (1 kept by a read-only window)."),
              std::string::npos)
        << partial.text;
}

// A card CPU's step goes to the step routes with ?cpu=, its registers follow; the text names where the card and the
// main CPU stand. Another run action refuses the card CPU
TEST_F(McpDebugTools_Test, CardCpu_StepsGoToTheCardsRoutes)
{
    Json::Value reply;
    reply["status"] = "success";
    reply["message"] = "Step over of cpu gs completed";
    reply["stop"]["cpu"] = "gs";
    reply["stop"]["reason"] = "step";
    reply["stop"]["cpu_pc"] = 0x4003;
    reply["pc"] = 0x4003;
    reply["sp"] = 0x7F00;
    reply["main_pc"] = 0x3D2F;
    reply["state"] = "paused";
    _caller->routes["POST /api/v1/emulator/emu-1/stepover?cpu=gs"] = {200, reply};

    Json::Value args;
    args["action"] = "step_over";
    args["cpu"] = "gs";
    const mcp::ToolResult result = Run("control_execution", args);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(_caller->Last("POST", "/api/v1/emulator/emu-1/stepover?cpu=gs"), nullptr);
    EXPECT_NE(_caller->Last("GET", "/api/v1/emulator/emu-1/registers?cpu=gs"), nullptr) << "the card's registers";
    EXPECT_NE(result.text.find("Step over of cpu gs completed. Card CPU gs at $4003; main CPU at $3D2F."),
              std::string::npos)
        << result.text;

    args["action"] = "step_n";
    args["count"] = 5;
    ASSERT_FALSE(Run("control_execution", args).isError);
    const FakeCaller::RecordedCall* steps = _caller->Last("POST", "/api/v1/emulator/emu-1/steps?cpu=gs");
    ASSERT_NE(steps, nullptr);
    EXPECT_EQ(steps->body["count"].asUInt(), 5u);

    // Run to the cursor: the main CPU's run until PC with ?cpu=
    args["action"] = "run_until_pc";
    args["pc"] = 0x4010;
    ASSERT_FALSE(Run("control_execution", args).isError);
    const FakeCaller::RecordedCall* runTo = _caller->Last("POST", "/api/v1/emulator/emu-1/skip_until?cpu=gs");
    ASSERT_NE(runTo, nullptr);
    EXPECT_EQ(runTo->body["pc"].asUInt(), 0x4010u);

    args["action"] = "run_frame";
    const mcp::ToolResult refused = Run("control_execution", args);
    EXPECT_TRUE(refused.isError);
    EXPECT_NE(refused.text.find("a card CPU takes step, step_n, step_over, step_out and run_until_pc"),
              std::string::npos)
        << refused.text;
}

// card_run_to goes to POST /card_run_to with cpu (gs by default), until and value; the text is the server's message
// and where both CPUs stand (an agent may read only the text); a breakpoint that ended it is named; no until is refused
TEST_F(McpDebugTools_Test, CardCpu_RunToGoesToTheCardRunRoute)
{
    Json::Value reply;
    reply["status"] = "success";
    reply["message"] = "Ran cpu gs to card cycle 120000: stopped at card cycle 120007, #0278";
    reply["stop"]["cpu"] = "gs";
    reply["stop"]["reason"] = "step";
    reply["stop"]["cpu_pc"] = 0x0278;
    reply["cpu"] = "gs";
    reply["until"] = "cycle";
    reply["hit"] = true;
    reply["pc"] = 0x0278;
    reply["sp"] = 0x7F00;
    reply["main_pc"] = 0x3D2F;
    reply["card_cycle"] = 120007;
    reply["main_t"] = 34900;
    reply["frame"] = 12;
    reply["state"] = "paused";
    _caller->routes["POST /api/v1/emulator/emu-1/card_run_to"] = {200, reply};

    Json::Value args;
    args["action"] = "card_run_to";
    args["until"] = "cycle";
    args["value"] = 120000;
    const mcp::ToolResult result = Run("control_execution", args);
    ASSERT_FALSE(result.isError) << result.text;
    const FakeCaller::RecordedCall* call = _caller->Last("POST", "/api/v1/emulator/emu-1/card_run_to");
    ASSERT_NE(call, nullptr);
    EXPECT_EQ(call->body["cpu"].asString(), "gs") << "gs by default";
    EXPECT_EQ(call->body["until"].asString(), "cycle");
    EXPECT_EQ(call->body["value"].asUInt(), 120000u);
    EXPECT_NE(result.text.find("Ran cpu gs to card cycle 120000: stopped at card cycle 120007, #0278. Card CPU gs at "
                               "$0278 (card cycle 120007); main CPU at $3D2F (T 34900, frame 12)."),
              std::string::npos)
        << result.text;
    EXPECT_EQ(result.structured["card_cycle"].asInt(), 120007);

    Json::Value hit = reply;
    hit["message"] = "Stopped before the run of cpu ms to its next host command ended";
    hit["hit"] = false;
    hit["cpu"] = "ms";
    hit["stop"]["cpu"] = "main";
    hit["stop"]["reason"] = "breakpoint";
    hit["stop"]["breakpoint_id"] = 3;
    hit["stop"]["access"] = "execute";
    hit["stop"]["address"] = 0x8002;
    _caller->routes["POST /api/v1/emulator/emu-1/card_run_to"] = {200, hit};
    args["until"] = "command";
    args["cpu"] = "ms";
    args.removeMember("value");
    const mcp::ToolResult stopped = Run("control_execution", args);
    ASSERT_FALSE(stopped.isError) << stopped.text;
    EXPECT_EQ(_caller->Last("POST", "/api/v1/emulator/emu-1/card_run_to")->body["cpu"].asString(), "ms");
    EXPECT_FALSE(_caller->Last("POST", "/api/v1/emulator/emu-1/card_run_to")->body.isMember("value"));
    EXPECT_NE(stopped.text.find("Stopped at breakpoint #3 of cpu main (execute) at $8002."), std::string::npos)
        << stopped.text;

    Json::Value refusal;
    refusal["error"] = "Bad Request";
    refusal["message"] = "Unknown run 'sideways' (cycle, int, command, main_t)";
    _caller->routes["POST /api/v1/emulator/emu-1/card_run_to"] = {400, refusal};
    args["until"] = "sideways";
    const mcp::ToolResult bad = Run("control_execution", args);
    EXPECT_TRUE(bad.isError);
    EXPECT_NE(bad.text.find("Unknown run 'sideways'"), std::string::npos) << bad.text;

    args.removeMember("until");
    const mcp::ToolResult missing = Run("control_execution", args);
    EXPECT_TRUE(missing.isError);
    EXPECT_NE(missing.text.find("card_run_to requires 'until'"), std::string::npos) << missing.text;
}

/// analyze_performance cpuprofile: every op is a POST /cpuprofile/{op} with the options as given (series is the core's
/// frames: frames is porttrace's frame count here); the core answer's text reaches content[]
TEST_F(McpDebugTools_Test, AnalyzePerformance_CpuProfileForwardsTheOpAndCarriesTheText)
{
    Json::Value reportBody;
    reportBody["text"] = "CPU profile, 50 frames\n  sub_8100  self 41.2 %";
    _caller->routes["POST /api/v1/emulator/emu-1/cpuprofile/report"] = {200, reportBody};

    Json::Value start;
    start["action"] = "cpuprofile";
    start["op"] = "start";
    start["beam"] = true;
    start["series"] = false;
    start["ring_kib"] = 128;
    ASSERT_FALSE(Run("analyze_performance", start).isError);
    const FakeCaller::RecordedCall* started = _caller->Last("POST", "/api/v1/emulator/emu-1/cpuprofile/start");
    ASSERT_NE(started, nullptr);
    EXPECT_TRUE(started->body["beam"].asBool());
    EXPECT_FALSE(started->body["frames"].asBool()) << "series goes as frames";
    EXPECT_EQ(started->body["ring_kib"].asUInt(), 128u);
    EXPECT_FALSE(started->body.isMember("series"));

    Json::Value report;
    report["action"] = "cpuprofile";
    report["op"] = "report";
    report["since"] = "level2";
    report["top"] = 10;
    const mcp::ToolResult answer = Run("analyze_performance", report);
    ASSERT_FALSE(answer.isError) << answer.text;
    const FakeCaller::RecordedCall* asked = _caller->Last("POST", "/api/v1/emulator/emu-1/cpuprofile/report");
    ASSERT_NE(asked, nullptr);
    EXPECT_EQ(asked->body["since"].asString(), "level2");
    EXPECT_EQ(asked->body["top"].asUInt(), 10u);
    EXPECT_NE(answer.text.find("sub_8100  self 41.2 %"), std::string::npos) << answer.text;

    Json::Value status;
    status["action"] = "cpuprofile";
    ASSERT_FALSE(Run("analyze_performance", status).isError);
    EXPECT_NE(_caller->Last("POST", "/api/v1/emulator/emu-1/cpuprofile/status"), nullptr) << "op defaults to status";

    Json::Value bad;
    bad["action"] = "cpuprofile";
    bad["op"] = "report/../stop";
    EXPECT_TRUE(Run("analyze_performance", bad).isError) << "an op is one path segment";
}

// Debugger-model Phase 3 stage 3: every MCP action that takes `cpu` sends it on its route (one row per action); the
// card's absent or refused answers carry the error code in the text and in structuredContent
TEST_F(McpDebugTools_Test, CardCpu_EveryCpuActionSendsTheCpuAndTheErrorCode)
{
    struct Row
    {
        const char* tool;
        const char* action;   // debug_code's action, or inspect_state's aspect
        const char* method;
        const char* path;     // the route called (before its query)
        const char* bodyCpu;  // the body's cpu, or nullptr when the query carries it (cpu=gs)
    };
    const Row rows[] = {
        {"inspect_state", "snapshot", "GET", "/api/v1/emulator/emu-1/debug/snapshot", nullptr},
        {"inspect_state", "memory_banks", "GET", "/api/v1/emulator/emu-1/memory/info", nullptr},
        {"inspect_state", "debug_targets", "GET", "/api/v1/emulator/emu-1/debug/targets", nullptr},
        {"inspect_state", "pchist", "GET", "/api/v1/emulator/emu-1/debug/pchist", nullptr},
        {"inspect_state", "stack", "GET", "/api/v1/emulator/emu-1/registers", nullptr},
        {"debug_code", "disassemble", "GET", "/api/v1/emulator/emu-1/disasm", nullptr},
        {"debug_code", "assemble", "POST", "/api/v1/emulator/emu-1/assemble", "gs"},
        {"debug_code", "find_bytes", "POST", "/api/v1/emulator/emu-1/memory/find", "gs"},
    };
    for (const Row& row : rows)
    {
        SCOPED_TRACE(std::string(row.tool) + " " + row.action);
        _caller->calls.clear();
        Json::Value args;
        args["cpu"] = "gs";
        if (std::string(row.tool) == "inspect_state")
            args["aspects"].append(row.action);
        else
        {
            args["action"] = row.action;
            args["code"] = "nop";
            args["pattern_hex"] = "C3";
        }
        Run(row.tool, args);
        bool sent = false;
        for (const FakeCaller::RecordedCall& call : _caller->calls)
            if (call.method == row.method && call.path.rfind(row.path, 0) == 0)
                sent |= row.bodyCpu ? call.body["cpu"].asString() == row.bodyCpu
                                    : std::string(row.action) == "debug_targets" ||
                                          call.path.find("cpu=gs") != std::string::npos;
        EXPECT_TRUE(sent) << "no " << row.method << " " << row.path;
    }

    // A refusal of the card CPU: the code in the text (content[]) and in the structured body
    Json::Value refused;
    refused["error"] = "Bad Request";
    refused["message"] = "cpu gs: the disassembly of a machine page is the main CPU's only";
    refused["code"] = "not_supported";
    _caller->routes["GET /api/v1/emulator/emu-1/disasm?count=16&cpu=gs"] = {400, refused};
    Json::Value disasm;
    disasm["action"] = "disassemble";
    disasm["cpu"] = "gs";
    const mcp::ToolResult answer = Run("debug_code", disasm);
    EXPECT_TRUE(answer.isError);
    EXPECT_NE(answer.text.find("(code: not_supported)"), std::string::npos) << answer.text;
    EXPECT_EQ(answer.structured["code"].asString(), "not_supported");

    // trace is the main CPU's: refused before any call
    _caller->calls.clear();
    Json::Value trace;
    trace["action"] = "trace";
    trace["cpu"] = "gs";
    const mcp::ToolResult traced = Run("debug_code", trace);
    EXPECT_TRUE(traced.isError);
    EXPECT_EQ(traced.structured["code"].asString(), "not_supported");
    EXPECT_NE(traced.text.find("(code: not_supported)"), std::string::npos) << traced.text;
    for (const FakeCaller::RecordedCall& call : _caller->calls)
        EXPECT_EQ(call.path.find("calltrace"), std::string::npos) << call.path;
}

/// bp_event_kinds reads the event-kind catalog (core EventKinds) through GET /debug/event-kinds; the text names every
/// kind with its CPU and what it needs where it cannot fire, then the chips
TEST_F(McpDebugTools_Test, ControlExecution_EventKindsListsTheCatalog)
{
    StateNode catalog = EventKinds::Catalog(nullptr);
    for (auto& [key, value] : catalog.members)
        if (key == "events")
            for (StateNode& e : value.items)
                if (e.find("name")->s == "int_accept")
                    e["fires"] = true;
    _caller->routes["GET /api/v1/emulator/emu-1/debug/event-kinds"] = {200, StateNodeToJson(catalog)};
    Json::Value args;
    args["action"] = "bp_event_kinds";
    const mcp::ToolResult result = Run("control_execution", args);
    ASSERT_FALSE(result.isError) << result.text;
    ASSERT_NE(_caller->Last("GET", "/api/v1/emulator/emu-1/debug/event-kinds"), nullptr);
    EXPECT_EQ(result.structured["events"].size(), static_cast<Json::ArrayIndex>(GSCardEvent::Count));
    EXPECT_NE(result.text.find("Event kinds on emu-1: " + std::to_string(static_cast<int>(GSCardEvent::Count)) +
                               ", 1 can fire here"),
              std::string::npos)
        << result.text;
    EXPECT_NE(result.text.find("\n+ int_accept [main] "), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("\n- card_command [gs] the card read the host's command"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("(needs a NeoGS card)"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("\n- opl4 0x0000-0x01FF "), std::string::npos) << result.text;
}

/// inspect_state boards: a catalog board's line carries its report's summary
TEST_F(McpDebugTools_Test, InspectState_BoardsShowTheCatalogSummary)
{
    Json::Value board;
    board["id"] = "fdc";
    board["title"] = "Disk controller";
    board["device"] = "WD1793 (Beta Disk)";
    board["cpu"] = "main";
    board["available"] = true;
    board["source"] = "catalog";
    board["actions"] = Json::Value(Json::arrayValue);
    Json::Value list;
    list["boards"].append(board);
    _caller->routes["GET /api/v1/emulator/emu-1/debug/boards"] = {200, list};
    Json::Value args;
    args["aspects"].append("boards");
    const mcp::ToolResult result = Run("inspect_state", args);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("fdc - Disk controller (cpu main): WD1793 (Beta Disk)"), std::string::npos) << result.text;
}

/// analyze_performance section_timer: the start options and the live marker edits reach POST /section-timer, markers
/// reads GET /section-timer/markers, the text of each answer is in content[]; emulator_manage feature says the
/// opcode markers it took
TEST_F(McpDebugTools_Test, SectionTimer_MarkersAndFeatureDetail)
{
    // The server refuses an argument its schema does not name: every option the ops take is in it
    const mcp::ToolDefinition* tool = _registry->Find("analyze_performance");
    ASSERT_NE(tool, nullptr);
    for (const char* name : {"kind", "pair", "name", "opcodes", "opcode_pairs", "stack", "offset", "limit"})
        EXPECT_TRUE(tool->inputSchema["properties"].isMember(name)) << name;

    Json::Value started;
    started["active"] = true;
    started["text"] = "opcode markers on: op1 = LD B,B (#40) start / LD C,C (#49) end";
    _caller->routes["POST /api/v1/emulator/emu-1/section-timer"] = {200, started};
    Json::Value start;
    start["action"] = "section_timer";
    start["op"] = "start";
    start["opcodes"] = false;
    start["stack"] = true;
    start["opcode_pairs"].append("op1=b:c");
    start["sections"].append("addr=#8001:#8005");
    start["name"] = "ignored";
    mcp::ToolResult result = Run("analyze_performance", start);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("opcode markers on"), std::string::npos) << result.text;
    const FakeCaller::RecordedCall* post = _caller->Last("POST", "/api/v1/emulator/emu-1/section-timer");
    ASSERT_NE(post, nullptr);
    EXPECT_EQ(post->body["action"].asString(), "start");
    EXPECT_FALSE(post->body["opcodes"].asBool());
    EXPECT_TRUE(post->body["stack"].asBool());
    EXPECT_EQ(post->body["opcode_pairs"][0].asString(), "op1=b:c");
    EXPECT_FALSE(post->body.isMember("name")) << "start takes the start options only";

    Json::Value add;
    add["action"] = "section_timer";
    add["op"] = "add";
    add["kind"] = "address";
    add["pair"] = "draw=#8100:#8200";
    ASSERT_FALSE(Run("analyze_performance", add).isError);
    post = _caller->Last("POST", "/api/v1/emulator/emu-1/section-timer");
    ASSERT_NE(post, nullptr);
    EXPECT_EQ(post->body["action"].asString(), "add");
    EXPECT_EQ(post->body["kind"].asString(), "address");
    EXPECT_EQ(post->body["pair"].asString(), "draw=#8100:#8200");

    Json::Value remove;
    remove["action"] = "section_timer";
    remove["op"] = "remove";
    remove["name"] = "draw";
    ASSERT_FALSE(Run("analyze_performance", remove).isError);
    post = _caller->Last("POST", "/api/v1/emulator/emu-1/section-timer");
    ASSERT_NE(post, nullptr);
    EXPECT_EQ(post->body["name"].asString(), "draw");

    Json::Value opcodes;
    opcodes["action"] = "section_timer";
    opcodes["op"] = "opcodes";
    EXPECT_TRUE(Run("analyze_performance", opcodes).isError) << "opcodes needs opcodes: true | false";
    opcodes["opcodes"] = false;
    ASSERT_FALSE(Run("analyze_performance", opcodes).isError);
    post = _caller->Last("POST", "/api/v1/emulator/emu-1/section-timer");
    ASSERT_NE(post, nullptr);
    EXPECT_EQ(post->body["action"].asString(), "opcodes");
    EXPECT_FALSE(post->body["enabled"].asBool());

    Json::Value pairs;
    pairs["text"] = "1 marker pair(s):\n- op1 #40..#49 (opcode)";
    _caller->routes["GET /api/v1/emulator/emu-1/section-timer/markers"] = {200, pairs};
    Json::Value markers;
    markers["action"] = "section_timer";
    markers["op"] = "markers";
    result = Run("analyze_performance", markers);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("op1 #40..#49"), std::string::npos) << result.text;

    Json::Value enabled;
    enabled["feature_id"] = "sectiontimer";
    enabled["enabled"] = true;
    enabled["detail"] = "opcode markers on: op1 = LD B,B (#40) start / LD C,C (#49) end";
    _caller->routes["PUT /api/v1/emulator/emu-1/feature/sectiontimer"] = {200, enabled};
    Json::Value feature;
    feature["action"] = "feature";
    feature["name"] = "sectiontimer";
    feature["enabled"] = true;
    result = Run("emulator_manage", feature);
    ASSERT_FALSE(result.isError) << result.text;
    EXPECT_NE(result.text.find("Feature sectiontimer: on"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("op1 = LD B,B (#40)"), std::string::npos) << result.text;
}
