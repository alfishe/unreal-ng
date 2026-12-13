#include "mcp-peephole.h"

#include "mcp-tool-utils.h"

#include <algorithm>

namespace mcp
{

namespace
{

const std::vector<std::string>& PeepholeActions()
{
    static const std::vector<std::string> actions = {"start", "stop", "reset", "status", "report"};
    return actions;
}

void RegisterPeepholeImpl(ToolRegistry& registry)
{
    Json::Value schema;
    schema["type"] = "object";
    schema["properties"]["action"]["type"] = "string";
    SetSchemaEnum(schema["properties"]["action"], PeepholeActions());
    schema["properties"]["action"]["description"] =
        "start: watch the executed code (run the program meanwhile); stop: switch it off (the sites stay); reset: "
        "forget the sites; status: the totals; report: the findings ranked by what they would save";
    schema["properties"]["target"]["type"] = "string";
    schema["properties"]["target"]["default"] = "auto";
    schema["properties"]["target"]["description"] = "emulator id, or 'auto'";
    schema["properties"]["max_sites"]["type"] = "integer";
    schema["properties"]["max_sites"]["minimum"] = 256;
    schema["properties"]["max_sites"]["maximum"] = 1048576;
    schema["properties"]["max_sites"]["description"] = "start: instruction sites kept (default 65536)";
    schema["properties"]["replay"]["type"] = "boolean";
    schema["properties"]["replay"]["description"] = "start: count TTD replay passes too (a recording analysed offline)";
    schema["properties"]["reset"]["type"] = "boolean";
    schema["properties"]["reset"]["description"] = "start: forget the sites seen before";
    schema["properties"]["profile"]["type"] = "string";
    SetSchemaEnum(schema["properties"]["profile"], {"speed", "size", "both"});
    schema["properties"]["profile"]["description"] = "start (the default) / report: rank by T-states saved, bytes, or both";
    schema["properties"]["min_ratio"]["type"] = "number";
    schema["properties"]["min_ratio"]["description"] =
        "start (the default) / report: the share of executions a pattern must hold on (default 1.0: every one)";
    schema["properties"]["top"]["type"] = "integer";
    schema["properties"]["top"]["minimum"] = 1;
    schema["properties"]["top"]["maximum"] = 1000;
    schema["properties"]["top"]["description"] = "report: at most this many findings (default 20)";
    schema["properties"]["smc"]["type"] = "boolean";
    schema["properties"]["smc"]["description"] = "report: list the sites whose bytes changed (self-modifying code) too";
    schema["required"].append("action");

    registry.Register(
        "peephole",
        "Peephole hints from executed code: instructions that, on every execution seen, did work the code did not "
        "need - a register already held the value (redundant_load), another register held it (load_from_register), "
        "the value was old +/- 1 (inc_dec), one half of a pair kept its value (ld_half), LD b,n : LD c,m (ld_pair), "
        "INC/DEC rr never carried into the high byte (rr_no_carry), OR A / AND A with the carry already clear, CALL "
        "X : RET (call_ret). Ranked by T-states saved over the run (contention excluded). Start, run the program, "
        "report. Not proof: other paths, flags or timing may need the instruction. Free when off.",
        std::move(schema),
        [](const Json::Value& args, IApiCaller& caller, ToolCallback done, const ProgressFn&) {
            const std::string action = args["action"].asString();
            const auto& actions = PeepholeActions();
            if (std::find(actions.begin(), actions.end(), action) == actions.end())
            {
                done(ToolResult::Error(UnknownValueText("action", action, actions, "peephole: ")));
                return;
            }
            const bool post = action == "start" || action == "stop" || action == "reset";
            auto body = std::make_shared<Json::Value>(Json::objectValue);
            std::string query;
            const auto put = [&](const char* name) {
                if (!args.isMember(name))
                    return;
                if (post)
                    (*body)[name] = args[name];
                else
                {
                    const Json::Value& v = args[name];
                    const std::string text = v.isBool() ? (v.asBool() ? "true" : "false")
                                             : v.isIntegral() ? std::to_string(v.asInt64())
                                             : v.isNumeric()  ? std::to_string(v.asDouble())
                                                              : v.asString();
                    query += (query.empty() ? "?" : "&") + std::string(name) + "=" + text;
                }
            };
            if (action == "start")
                for (const char* name : {"max_sites", "replay", "reset", "profile", "min_ratio"})
                    put(name);
            else if (action == "report")
                for (const char* name : {"top", "profile", "min_ratio", "smc"})
                    put(name);
            TargetResolver::ResolveFromArgs(args, caller, [action, post, query, body, &caller, done](bool ok, const std::string& id) {
                if (!ok)
                {
                    done(ToolResult::Error(id));
                    return;
                }
                caller.Call(post ? "POST" : "GET", Endpoint(id, "/peephole/" + action) + query, post ? body.get() : nullptr,
                            [body, done](int status, Json::Value response) {
                                const std::string text = response.get("text", "").asString();
                                if (status < 200 || status >= 300)
                                {
                                    const std::string message = response.get("message", "").asString();
                                    done(ToolResult::Error(!message.empty() ? "peephole: " + message
                                                                            : "peephole failed (HTTP " + std::to_string(status) +
                                                                                  "): " + DescribeErrorBody(response)));
                                    return;
                                }
                                done(ToolResult::Ok(text, std::move(response)));
                            });
            });
        });
}

}  // namespace

void RegisterPeephole(ToolRegistry& registry)
{
    RegisterPeepholeImpl(registry);
}

} // namespace mcp
