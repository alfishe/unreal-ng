#include "mcp-irq.h"

#include "mcp-tool-utils.h"

#include <algorithm>

namespace mcp
{

namespace
{

const std::vector<std::string>& IrqActions()
{
    static const std::vector<std::string> actions = {"start", "stop", "reset", "status", "report"};
    return actions;
}

void RegisterIrqImpl(ToolRegistry& registry)
{
    Json::Value schema;
    schema["type"] = "object";
    schema["properties"]["action"]["type"] = "string";
    SetSchemaEnum(schema["properties"]["action"], IrqActions());
    schema["properties"]["action"]["description"] =
        "status: the frame INT counters (always on); start: capture events (run the program meanwhile); report: the "
        "counters, the newest events and where pulses were lost; stop: end the capture (events stay); reset: zero the "
        "counters and forget the events";
    schema["properties"]["target"]["type"] = "string";
    schema["properties"]["target"]["default"] = "auto";
    schema["properties"]["target"]["description"] = "emulator id, or 'auto'";
    schema["properties"]["events"]["type"] = "array";
    schema["properties"]["events"]["items"]["type"] = "string";
    SetSchemaEnum(schema["properties"]["events"]["items"], {"missed", "guard_busy", "late"});
    schema["properties"]["events"]["description"] = "start: what to record (default missed, guard_busy)";
    schema["properties"]["max_events"]["type"] = "integer";
    schema["properties"]["max_events"]["minimum"] = 0;
    schema["properties"]["max_events"]["maximum"] = 65536;
    schema["properties"]["max_events"]["description"] = "start: records kept, the newest (default 256)";
    schema["properties"]["late_t"]["type"] = "integer";
    schema["properties"]["late_t"]["minimum"] = 0;
    schema["properties"]["late_t"]["description"] =
        "start: late = accepted more than this many T-states after the rise (default 200; alone it turns late on)";
    schema["properties"]["guards"]["type"] = "array";
    schema["properties"]["guards"]["description"] =
        "start: memory flags read at each acceptance, [{name, at: \"$5C78\" | \"ram2:$0100\" or symbol, type: u8 | "
        "u16le, idle: 0}]; a non-idle value counts as busy (at most 16)";
    schema["properties"]["guards"]["items"]["type"] = "object";
    schema["properties"]["file"]["type"] = "string";
    schema["properties"]["file"]["description"] = "start: a configuration file on the emulator's host instead";
    schema["properties"]["top"]["type"] = "integer";
    schema["properties"]["top"]["minimum"] = 1;
    schema["properties"]["top"]["maximum"] = 1000;
    schema["properties"]["top"]["description"] = "report: at most this many events and places (default 20)";
    schema["required"].append("action");

    registry.Register(
        "irq",
        "Frame INT diagnostics: how many of the machine's frame interrupt pulses were raised, accepted, accepted twice, "
        "or missed and why (DI, DI+HALT, EI shadow, IFF1 set but no boundary inside the pulse, NMI), plus acceptance "
        "latency - always counted. start captures each missed pulse with PC / page / SP / IFF / IM, the places pulses "
        "were lost, acceptances while a guard flag was busy, and late acceptances; report symbolizes them. Lost "
        "interrupts slow music, skip frame counters and drift game timing. A missed pulse alone does not prove the "
        "program skipped its work.",
        std::move(schema),
        [](const Json::Value& args, IApiCaller& caller, ToolCallback done, const ProgressFn&) {
            const std::string action = args["action"].asString();
            const auto& actions = IrqActions();
            if (std::find(actions.begin(), actions.end(), action) == actions.end())
            {
                done(ToolResult::Error(UnknownValueText("action", action, actions, "irq: ")));
                return;
            }
            const bool post = action == "start" || action == "stop" || action == "reset";
            auto body = std::make_shared<Json::Value>(Json::objectValue);
            std::string query;
            if (action == "start")
            {
                for (const char* name : {"events", "max_events", "late_t", "file"})
                    if (args.isMember(name))
                        (*body)[name] = args[name];
                if (args.isMember("guards"))
                {
                    Json::Value config(Json::objectValue);
                    config["version"] = 1;
                    config["guards"] = args["guards"];
                    (*body)["config"] = config;
                }
            }
            else if (action == "report" && args.isMember("top"))
                query = "?top=" + std::to_string(args["top"].asInt64());
            TargetResolver::ResolveFromArgs(args, caller, [action, post, query, body, &caller, done](bool ok, const std::string& id) {
                if (!ok)
                {
                    done(ToolResult::Error(id));
                    return;
                }
                caller.Call(post ? "POST" : "GET", Endpoint(id, "/irq/" + action) + query, post ? body.get() : nullptr,
                            [body, done](int status, Json::Value response) {
                                const std::string text = response.get("text", "").asString();
                                if (status < 200 || status >= 300)
                                {
                                    const std::string message = response.get("message", "").asString();
                                    done(ToolResult::Error(!message.empty() ? "irq: " + message
                                                                            : "irq failed (HTTP " + std::to_string(status) +
                                                                                  "): " + DescribeErrorBody(response)));
                                    return;
                                }
                                done(ToolResult::Ok(text, std::move(response)));
                            });
            });
        });
}

}  // namespace

void RegisterIrq(ToolRegistry& registry)
{
    RegisterIrqImpl(registry);
}

} // namespace mcp
