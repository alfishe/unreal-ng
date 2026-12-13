#include "mcp-plan.h"

#include "mcp-tool-utils.h"

namespace mcp
{

namespace
{

const std::vector<std::string>& PlanActions()
{
    static const std::vector<std::string> actions = {"run", "validate"};
    return actions;
}

void RegisterPlanImpl(ToolRegistry& registry)
{
    Json::Value schema;
    schema["type"] = "object";
    schema["properties"]["action"]["type"] = "string";
    SetSchemaEnum(schema["properties"]["action"], PlanActions());
    schema["properties"]["action"]["description"] =
        "run: run the plan on the paused machine, one report; validate: parse it and check it against the machine, "
        "run nothing";
    schema["properties"]["target"]["type"] = "string";
    schema["properties"]["target"]["default"] = "auto";
    schema["properties"]["target"]["description"] = "emulator id, or 'auto'";
    schema["properties"]["plan"]["type"] = "object";
    schema["properties"]["plan"]["description"] =
        "{version: 1, start?: {snapshot: file} (load it first: two runs give the same report), invariants?: a rule "
        "document or file (as the invariants tool loads; on_violation fail fails the step), steps: [...]}. Steps (op): set {registers}, write / expect_memory {addr | page+offset | symbol, "
        "hex}, fill {.., length, value}, port {port, value}, nextreg {index, value}, input {events: [{frame, key, "
        "hold}]}, run {tstates, until_pc?, until_page?}, run_frames {frames}, run_until {if | text | screen | event, "
        "max_frames}, call {pc | symbol, return_pc, tstates}, repeat {count, steps}, let {name, value}, expect {left, "
        "right, compare: eq|ne|lt|le|gt|ge}, expect_regs {registers}, expect_screen {digest | changed | unchanged | "
        "text | similar: {reference: png, min_ssim, window?, area?: full|screen}}, read {.., length}, read_regs, read_state, capture {path, mode}, checkpoint {path}. Every step takes a "
        "name. Operands: a number, {register}, {addr|page+offset|symbol, type: u8|u16le|u32le|i8|i16le|i32le|u16be, "
        "mask, add}, {saved: <let name>}, {metric: last_tstates | tstates | frames | interrupts | missed_interrupts | "
        "irq:<raised|accepted|retriggered|missed|missed_di|missed_di_halt|missed_ei_shadow|missed_iff1_set|missed_nmi|"
        "masked|guard_busy|late> | span:<section>.<count|max|median|p95|over_budget>}, all counted from the plan's "
        "start";
    schema["properties"]["path"]["type"] = "string";
    schema["properties"]["path"]["description"] = "A plan file on the emulator's host, instead of plan";
    schema["properties"]["out"]["type"] = "string";
    schema["properties"]["out"]["description"] = "run: also write the report's JSON to this file";
    schema["required"].append("action");

    registry.Register(
        "plan",
        "Test plans: ordered steps against one paused machine in one call - set registers, write memory, OUT to a "
        "port, run with a T-state budget, call a routine and stop at its return (return_pc with SP back; a deeper "
        "pass goes on), repeat, compare registers / memory / saved values / T-states / interrupt counts, capture the "
        "screen or a snapshot. The whole plan is validated first (an invalid one changes nothing); the first failing "
        "step ends it, and the report names it with the repeat path, the values and the CPU state. Instead of a "
        "round trip per poke, run and read.",
        std::move(schema),
        [](const Json::Value& args, IApiCaller& caller, ToolCallback done, const ProgressFn&) {
            const std::string action = args["action"].asString();
            if (action != "run" && action != "validate")
            {
                done(ToolResult::Error(UnknownValueText("action", action, PlanActions(), "plan: ")));
                return;
            }
            if (args.isMember("plan") == args.isMember("path"))
            {
                done(ToolResult::Error("plan: give 'plan' (the JSON object) or 'path' (a plan file)"));
                return;
            }
            auto body = std::make_shared<Json::Value>(Json::objectValue);
            if (args.isMember("plan"))
                (*body)["plan"] = args["plan"];
            else
                (*body)["path"] = args["path"];
            if (action == "run" && args.isMember("out"))
                (*body)["out"] = args["out"];
            TargetResolver::ResolveFromArgs(args, caller, [action, body, &caller, done](bool ok, const std::string& id) {
                if (!ok)
                {
                    done(ToolResult::Error(id));
                    return;
                }
                caller.Call("POST", Endpoint(id, "/plan/" + action), body.get(), [body, done](int status, Json::Value response) {
                    const std::string text = response.get("text", "").asString();
                    if (status < 200 || status >= 300)
                    {
                        done(ToolResult::Error(text.empty() ? "plan failed (HTTP " + std::to_string(status) + "): " +
                                                                  DescribeErrorBody(response)
                                                            : text));
                        return;
                    }
                    done(ToolResult::Ok(text, std::move(response)));
                });
            });
        });
}

}  // namespace

void RegisterPlan(ToolRegistry& registry)
{
    RegisterPlanImpl(registry);
}

} // namespace mcp
