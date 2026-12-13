#include "mcp-invariants.h"

#include "mcp-tool-utils.h"

#include <algorithm>

namespace mcp
{

namespace
{

const std::vector<std::string>& InvariantActions()
{
    static const std::vector<std::string> actions = {"load", "list", "clear", "violations"};
    return actions;
}

void RegisterInvariantsImpl(ToolRegistry& registry)
{
    Json::Value schema;
    schema["type"] = "object";
    schema["properties"]["action"]["type"] = "string";
    SetSchemaEnum(schema["properties"]["action"], InvariantActions());
    schema["properties"]["action"]["description"] =
        "load: arm rules (replaces the rules and the violations); list: the rules and their counts; clear: remove "
        "them; violations: the records";
    schema["properties"]["target"]["type"] = "string";
    schema["properties"]["target"]["default"] = "auto";
    schema["properties"]["target"]["description"] = "emulator id, or 'auto'";
    schema["properties"]["rules"]["type"] = "object";
    schema["properties"]["rules"]["description"] =
        "load: {version: 1, rules: [...], max_violations?: 1000, on_violation?: record|stop|fail}. A rule: {name, "
        "kind: readonly | exec_only_in | sp_within | write_before_read, ranges: [\"$8000-$9FFF\", \"ram2:$0000-$1FFF\", "
        "\"rom1\"] (sp_within: lo, hi), initial?: written|unwritten (write_before_read), on_violation?}. stop: the "
        "machine stops at the violation; fail: stop, and a running test plan fails";
    schema["properties"]["file"]["type"] = "string";
    schema["properties"]["file"]["description"] = "load: a rule file on the emulator's host (JSON, or Inspeccy .inv)";
    schema["properties"]["since"]["type"] = "integer";
    schema["properties"]["since"]["minimum"] = 0;
    schema["properties"]["since"]["description"] = "violations: the first record index (default 0; poll from 'next')";
    schema["properties"]["limit"]["type"] = "integer";
    schema["properties"]["limit"]["minimum"] = 1;
    schema["properties"]["limit"]["maximum"] = 10000;
    schema["properties"]["limit"]["description"] = "violations: at most this many records (default 100)";
    schema["properties"]["top"]["type"] = "integer";
    schema["properties"]["top"]["minimum"] = 0;
    schema["properties"]["top"]["maximum"] = 4096;
    schema["properties"]["top"]["description"] =
        "violations: the places shown first (rule, address, instruction; every violation counted, most first; "
        "default 10)";
    schema["required"].append("action");

    registry.Register(
        "invariants",
        "Live invariants: facts the program must keep while it runs, checked as it runs (no recording needed) - "
        "code / tables never written (readonly, Z80 or physical page ranges, any slot), code only executed from "
        "given ranges (exec_only_in), SP within bounds (sp_within), no byte read before it was written "
        "(write_before_read). Each violation is recorded with the rule, address, page, byte, PC, SP, frame and T; "
        "a rule may stop the machine there, or fail a running test plan. Free when nothing is loaded.",
        std::move(schema),
        [](const Json::Value& args, IApiCaller& caller, ToolCallback done, const ProgressFn&) {
            const std::string action = args["action"].asString();
            const auto& actions = InvariantActions();
            if (std::find(actions.begin(), actions.end(), action) == actions.end())
            {
                done(ToolResult::Error(UnknownValueText("action", action, actions, "invariants: ")));
                return;
            }
            if (action == "load" && args.isMember("rules") == args.isMember("file"))
            {
                done(ToolResult::Error("invariants load: give 'rules' (the rule document) or 'file' (a rule file)"));
                return;
            }
            auto body = std::make_shared<Json::Value>(Json::objectValue);
            std::string query;
            if (action == "load")
            {
                if (args.isMember("rules"))
                    (*body)["rules"] = args["rules"];
                else
                    (*body)["file"] = args["file"];
            }
            else if (action == "violations")
            {
                for (const char* name : {"since", "limit", "top"})
                    if (args.isMember(name) && args[name].isIntegral())
                        query += (query.empty() ? "?" : "&") + std::string(name) + "=" + std::to_string(args[name].asUInt64());
            }
            const bool post = action == "load" || action == "clear";
            TargetResolver::ResolveFromArgs(args, caller, [action, post, query, body, &caller, done](bool ok, const std::string& id) {
                if (!ok)
                {
                    done(ToolResult::Error(id));
                    return;
                }
                caller.Call(post ? "POST" : "GET", Endpoint(id, "/invariants/" + action) + query, post ? body.get() : nullptr,
                            [body, done](int status, Json::Value response) {
                                const std::string text = response.get("text", "").asString();
                                if (status < 200 || status >= 300)
                                {
                                    const std::string message = response.get("message", "").asString();
                                    done(ToolResult::Error(!message.empty() ? "invariants: " + message
                                                                            : "invariants failed (HTTP " + std::to_string(status) +
                                                                                  "): " + DescribeErrorBody(response)));
                                    return;
                                }
                                done(ToolResult::Ok(text, std::move(response)));
                            });
            });
        });
}

}  // namespace

void RegisterInvariants(ToolRegistry& registry)
{
    RegisterInvariantsImpl(registry);
}

} // namespace mcp
