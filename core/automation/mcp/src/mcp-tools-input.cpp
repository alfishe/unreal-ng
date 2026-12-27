// MCP core smart tools: type_input, mouse_input, joystick_input
//
// One source per tool of mcp-tools.cpp (compiled in parallel); the registry and its composition stay in
// mcp-tools.cpp, the shared declarations in mcp-tools-core.h.

#include "mcp-tools-core.h"

#include "mcp-compact.h"
#include "mcp-tool-utils.h"

#include <algorithm>
#include <cctype>
#include <cinttypes>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

namespace mcp
{

/// region <type_input>

namespace
{

/// The type_input actions: the schema enum and the unknown-action answer read this one list
const std::vector<std::string>& TypeInputActions()
{
    static const std::vector<std::string> actions = {"type", "tap", "press", "release", "set", "combo", "schedule", "macro", "release_all", "status", "list_keys", "route"};
    return actions;
}

} // namespace

void RegisterTypeInput(ToolRegistry& registry)
{
    Json::Value schema;
    schema["type"] = "object";
    schema["properties"]["action"]["type"] = "string";
    SetSchemaEnum(schema["properties"]["action"], TypeInputActions());
    schema["properties"]["action"]["description"] =
        "Input operation. 'type' sends text (auto-shift; a line end presses ENTER; a character no key types refuses the text); 'tap' presses a key for N frames (count: N taps in a row); 'combo' presses several keys at once; "
        "'set' makes exactly the keys of 'keys' held and releases every other injected key in one call ([] releases all; a "
        "game's control state per step without a press and a release per key; an unknown name changes nothing); "
        "'schedule' queues timed keys the next run plays (keys [\"10:p*20\", \"40:o*30\"]: p pressed after 10 frames, held 20; "
        "then one run_frames / run_until plays a whole input sequence instead of press, run, release); "
        "'route' sets where keys go (route = auto | matrix | ps2 | both: the ZX matrix, the PS/2 keyboard controller of a ZX-Evo / "
        "ATM Turbo 2+, both); 'status' shows it.";
    schema["properties"]["route"]["type"] = "string";
    schema["properties"]["route"]["enum"] = Json::Value(Json::arrayValue);
    for (const char* route : {"auto", "matrix", "ps2", "both"})
        schema["properties"]["route"]["enum"].append(route);
    schema["properties"]["route"]["description"] = "For 'route': where host and injected keys go";
    schema["properties"]["target"]["type"] = "string";
    schema["properties"]["target"]["default"] = "auto";
    schema["properties"]["text"]["type"] = "string";
    schema["properties"]["text"]["description"] = "Text for 'type' (BASIC command when tokenized=true)";
    schema["properties"]["key"]["type"] = "string";
    schema["properties"]["key"]["description"] =
        "Key name for tap/press/release (see list_keys), or keys held together joined with '+' (\"w+o\", \"caps+1\")";
    schema["properties"]["keys"]["type"] = "array";
    schema["properties"]["keys"]["items"]["type"] = "string";
    schema["properties"]["keys"]["description"] =
        "Key names for 'combo' and 'set': a list, one name per item ([\"w\", \"o\"]); 'set': the complete held state, [] = none; "
        "'schedule': items F:KEY[+KEY][*H] (pressed F frames on, held H, default 2), e.g. [\"10:p*20\", \"40:caps+1\"]"
        "; a gate if(COND) (a frame-end condition) or bp(ID)#N (N more hits of breakpoint ID) waits for the machine, the items after it count from there, e.g. [\"if(PW(5,#100)==3)\", \"0:space*4\", \"30:enter\"]";
    schema["properties"]["name"]["type"] = "string";
    schema["properties"]["name"]["description"] = "Macro name for 'macro'";
    schema["properties"]["frames"]["type"] = "integer";
    schema["properties"]["frames"]["default"] = 2;
    schema["properties"]["frames"]["description"] = "Hold duration in frames for tap/combo";
    schema["properties"]["count"]["type"] = "integer";
    schema["properties"]["count"]["default"] = 1;
    schema["properties"]["count"]["description"] = "tap/combo: taps in a row, 1..100 (move a menu cursor N rows in one call)";
    schema["properties"]["gap_frames"]["type"] = "integer";
    schema["properties"]["gap_frames"]["default"] = 0;
    schema["properties"]["gap_frames"]["description"] =
        "tap/combo: frames to wait after each release before the next tap. Repeats of the same key are already spaced "
        "for the ROM (5 released frames: its KSTATE takes a press as new only then); raise it for a game with a slower scan";
    schema["properties"]["delay_frames"]["type"] = "integer";
    schema["properties"]["delay_frames"]["default"] = 2;
    schema["properties"]["delay_frames"]["description"] = "Inter-key delay for 'type'";
    schema["properties"]["tokenized"]["type"] = "boolean";
    schema["properties"]["tokenized"]["default"] = false;
    schema["properties"]["tokenized"]["description"] =
        "Type a BASIC line into the ROM editor (48K: keywords as keys; 128K: letters), every key verified on the "
        "ROM's control points; ENTER is not pressed. The reply names what happened (outcome/failure)";
    schema["required"].append("action");

    registry.Register(
        "type_input",
        "Send keyboard input to the emulator: type text or tokenized BASIC commands, tap/press/release keys, chords "
        "(combo), set the whole held-key state in one call (set), named macros, release_all for stuck keys. Use "
        "list_keys to discover key names.",
        std::move(schema),
        [](const Json::Value& args, IApiCaller& caller, ToolCallback done, const ProgressFn&) {
            std::string action = args["action"].asString();

            if (action == "status")
            {
                ResolveAndForward(args, "GET", "/keyboard/status", nullptr, caller, "Keyboard status", AppendFields(done));
                return;
            }
            if (action == "route")
            {
                if (!args.isMember("route"))
                {
                    done(ToolResult::Error("route requires 'route' (auto | matrix | ps2 | both)"));
                    return;
                }
                Json::Value body;
                body["route"] = args["route"].asString();
                ResolveAndForward(args, "POST", "/keyboard/route", &body, caller, "Keyboard route set", done);
                return;
            }
            if (action == "list_keys")
            {
                ResolveAndForward(args, "GET", "/keyboard/keys", nullptr, caller, "Known key names", AppendFields(done));
                return;
            }
            if (action == "release_all")
            {
                // The route says whether a queued schedule went with the keys (it would press them again)
                ResolveAndForward(args, "POST", "/keyboard/release_all", nullptr, caller, "Released all keys",
                                  [done](ToolResult result) {
                                      if (!result.isError && result.structured.isObject() &&
                                          result.structured.get("sequence_dropped", false).asBool())
                                          result.text += "; the queued key schedule was dropped too";
                                      done(std::move(result));
                                  });
                return;
            }
            if (action == "type")
            {
                if (!args.isMember("text"))
                {
                    done(ToolResult::Error("type requires 'text'"));
                    return;
                }
                Json::Value body;
                body["text"] = args["text"].asString();
                if (args.isMember("delay_frames")) body["delay_frames"] = args["delay_frames"].asUInt();
                if (args.isMember("tokenized")) body["tokenized"] = args["tokenized"].asBool();
                // tokenized: the route answers once the line is in the editor (it waits for keys queued before it)
                const bool tokenized = args.isMember("tokenized") && args["tokenized"].asBool();
                ResolveAndForward(args, "POST", "/keyboard/type", &body, caller,
                                  tokenized ? "Typed into the BASIC editor; ENTER not pressed (tap ENTER enters the line)"
                                            : "Text queued for typing (typed over the next frames while the machine runs)",
                                  done);
                return;
            }
            if (action == "tap" || action == "press" || action == "release")
            {
                if (!args.isMember("key"))
                {
                    done(ToolResult::Error(action + " requires 'key'"));
                    return;
                }
                Json::Value body;
                body["key"] = args["key"].asString();
                if (action == "tap" && args.isMember("frames")) body["frames"] = args["frames"].asUInt();
                if (action == "tap" && args.isMember("count")) body["count"] = args["count"].asUInt();
                if (action == "tap" && args.isMember("gap_frames")) body["gap_frames"] = args["gap_frames"].asUInt();
                std::string suffix = action == "tap" ? "/keyboard/tap" : (action == "press" ? "/keyboard/press" : "/keyboard/release");
                ResolveAndForward(args, "POST", suffix, &body, caller, "Key " + action + ": " + args["key"].asString(), done);
                return;
            }
            if (action == "set")
            {
                // The complete held state: a list (or one "w+o" text); [] releases every injected key
                if (!args.isMember("keys") || !(args["keys"].isArray() || args["keys"].isString()))
                {
                    done(ToolResult::Error("set requires 'keys': the keys to hold ([\"w\", \"o\"]; [] releases all)"));
                    return;
                }
                Json::Value body;
                body["keys"] = args["keys"];
                auto bodyCopy = std::make_shared<Json::Value>(body);
                TargetResolver::ResolveFromArgs(args, caller, [bodyCopy, &caller, done](bool ok, const std::string& idOrError) {
                    if (!ok)
                    {
                        done(ToolResult::Error(idOrError));
                        return;
                    }
                    const std::string id = idOrError;
                    caller.Call("POST", Endpoint(id, "/keyboard/set"), bodyCopy.get(), [bodyCopy, id, done](int status, Json::Value response) {
                        if (status >= 200 && status < 300)
                        {
                            // The route's message names the keys now held. Read before the move: the order of a
                            // call's arguments is unspecified (gcc moved the response first: "Keys set")
                            std::string text = response.get("message", "Keys set").asString() + " [target " + id + "]";
                            done(ToolResult::Ok(text, std::move(response)));
                            return;
                        }
                        done(ToolResult::Error(status == 0 ? "WebAPI unreachable — is the emulator running with WebAPI enabled (port 8090)?"
                                                           : "WebAPI returned HTTP " + std::to_string(status) + ": " +
                                                                 DescribeErrorBody(response)));
                    });
                });
                return;
            }
            if (action == "schedule")
            {
                if (!args.isMember("keys") || !(args["keys"].isArray() || args["keys"].isString()))
                {
                    done(ToolResult::Error("schedule requires 'keys': items F:KEY[+KEY][*H], e.g. [\"10:p*20\", \"40:o*30\"] "
                                           "(p pressed after 10 frames, held 20)"));
                    return;
                }
                Json::Value body;
                body["keys"] = args["keys"];
                ResolveAndForward(args, "POST", "/keyboard/schedule", &body, caller,
                                  "Key schedule queued: the next run_frames / run_until / resume plays it", done);
                return;
            }
            if (action == "combo")
            {
                if (!args.isMember("keys") || !args["keys"].isArray() || args["keys"].size() == 0)
                {
                    done(ToolResult::Error("combo requires 'keys' array"));
                    return;
                }
                Json::Value body;
                body["keys"] = args["keys"];
                if (args.isMember("frames")) body["frames"] = args["frames"].asUInt();
                if (args.isMember("count")) body["count"] = args["count"].asUInt();
                if (args.isMember("gap_frames")) body["gap_frames"] = args["gap_frames"].asUInt();
                ResolveAndForward(args, "POST", "/keyboard/combo", &body, caller, "Key combo tapped", done);
                return;
            }
            if (action == "macro")
            {
                if (!args.isMember("name"))
                {
                    done(ToolResult::Error("macro requires 'name'"));
                    return;
                }
                Json::Value body;
                body["name"] = args["name"].asString();
                ResolveAndForward(args, "POST", "/keyboard/macro", &body, caller, "Macro executed", done);
                return;
            }

            done(ToolResult::Error(UnknownValueText("action", action, TypeInputActions())));
        });
}

/// endregion </type_input>

/// region <mouse_input>

namespace
{

/// The mouse_input actions: the schema enum and the unknown-action answer read this one list
const std::vector<std::string>& MouseInputActions()
{
    static const std::vector<std::string> actions = {"move", "glide", "press", "release", "click", "buttons", "wheel", "release_all", "status"};
    return actions;
}

} // namespace

void RegisterMouseInput(ToolRegistry& registry)
{
    Json::Value schema;
    schema["type"] = "object";
    schema["properties"]["action"]["type"] = "string";
    SetSchemaEnum(schema["properties"]["action"], MouseInputActions());
    schema["properties"]["action"]["description"] =
        "The machine's own mouse (relative device): Kempston interface, the Sprinter's serial mouse, the ZX-Evo / "
        "TS-Conf PS/2 mouse; a machine without a mouse refuses with 409. 'move' shifts by dx/dy emulated pixels "
        "(-127..127); 'glide' moves up to -4096..4096 in steps the program follows (one per frame; input sent "
        "meanwhile queues behind it, so a click after a glide lands where it ended); 'click' presses a button for N "
        "frames. Input is applied immediately; call control_execution run_frames to let the program react. 'status' "
        "names the device and what it gives the guest (ports, serial line, PS/2). The Kempston mouse is on by default "
        "(feature kempstonmouse, [INPUT] Mouse=KEMPSTON in every shipped machine config) and answers ports #FADF "
        "(buttons) / #FBDF (X) / #FFDF (Y) outside TR-DOS - the standard decode is A9 = 1 with A5-A0 = #1F, so a program "
        "that reads a stick or keys at #DF gets the mouse counters; emulator_manage action=feature name=kempstonmouse "
        "enabled=false takes the mouse off the bus and frees those ports.";
    schema["properties"]["target"]["type"] = "string";
    schema["properties"]["target"]["default"] = "auto";
    schema["properties"]["dx"]["type"] = "integer";
    schema["properties"]["dx"]["minimum"] = -4096;
    schema["properties"]["dx"]["maximum"] = 4096;
    schema["properties"]["dx"]["description"] = "+ = right (move: -127..127; glide: -4096..4096; optional pre-move for click)";
    schema["properties"]["dy"]["type"] = "integer";
    schema["properties"]["dy"]["minimum"] = -4096;
    schema["properties"]["dy"]["maximum"] = 4096;
    schema["properties"]["dy"]["description"] = "+ = UP (move: -127..127; glide: -4096..4096; optional pre-move for click)";
    schema["properties"]["device"]["type"] = "string";
    schema["properties"]["device"]["description"] =
        "status: report this device of the machine (kempston, sprinter, evo-ps2, amx - the AMX mouse card); default the "
        "first fitted one";
    Json::Value buttonEnum(Json::arrayValue);
    for (const char* button : {"left", "right", "middle"})
    {
        buttonEnum.append(button);
    }
    schema["properties"]["button"]["type"] = "string";
    schema["properties"]["button"]["enum"] = buttonEnum;
    schema["properties"]["pressed"]["type"] = "array";
    schema["properties"]["pressed"]["items"]["type"] = "string";
    schema["properties"]["pressed"]["items"]["enum"] = buttonEnum;
    schema["properties"]["pressed"]["description"] = "Exact pressed set for 'buttons' ([] = none)";
    schema["properties"]["frames"]["type"] = "integer";
    schema["properties"]["frames"]["minimum"] = 1;
    schema["properties"]["frames"]["default"] = 2;
    schema["properties"]["frames"]["description"] = "Hold time for 'click'";
    schema["properties"]["steps"]["type"] = "integer";
    schema["properties"]["steps"]["minimum"] = -7;
    schema["properties"]["steps"]["maximum"] = 7;
    schema["properties"]["steps"]["description"] = "Wheel notches, + = away from user";
    schema["required"].append("action");

    registry.Register(
        "mouse_input",
        "Send mouse input to the machine's own mouse (Kempston, Sprinter serial, ZX-Evo PS/2): relative move (dx/dy), "
        "glide (long moves the program can follow), press/release/click buttons, set the exact pressed set, wheel "
        "steps, release_all, status. Values are forwarded as-is; the WebAPI validates ranges. The Kempston mouse is on "
        "by default and answers ports #FADF / #FBDF / #FFDF; emulator_manage action=feature name=kempstonmouse "
        "enabled=false frees them (a game that reads #DF for its own input).",
        std::move(schema),
        [](const Json::Value& args, IApiCaller& caller, ToolCallback done, const ProgressFn&) {
            std::string action = args["action"].asString();

            if (action == "status")
            {
                const std::string device = args.isMember("device") ? args["device"].asString() : std::string();
                ResolveAndForward(args, "GET", device.empty() ? "/mouse/status" : "/mouse/status?device=" + device,
                                  nullptr, caller, "Mouse status", AppendFields(done));
                return;
            }
            if (action == "glide")
            {
                if (!args.isMember("dx") && !args.isMember("dy"))
                {
                    done(ToolResult::Error("glide requires 'dx' or 'dy'"));
                    return;
                }
                Json::Value body;
                body["dx"] = args.isMember("dx") ? args["dx"] : Json::Value(0);
                body["dy"] = args.isMember("dy") ? args["dy"] : Json::Value(0);
                ResolveAndForward(args, "POST", "/mouse/glide", &body, caller, "Mouse glide started", done);
                return;
            }
            if (action == "release_all")
            {
                ResolveAndForward(args, "POST", "/mouse/release_all", nullptr, caller, "Released all mouse buttons", done);
                return;
            }
            if (action == "move")
            {
                if (!args.isMember("dx") && !args.isMember("dy"))
                {
                    done(ToolResult::Error("move requires 'dx' or 'dy'"));
                    return;
                }
                Json::Value body;
                body["dx"] = args.isMember("dx") ? args["dx"] : Json::Value(0);
                body["dy"] = args.isMember("dy") ? args["dy"] : Json::Value(0);
                ResolveAndForward(args, "POST", "/mouse/move", &body, caller, "Mouse moved", done);
                return;
            }
            if (action == "press" || action == "release")
            {
                if (!args.isMember("button"))
                {
                    done(ToolResult::Error(action + " requires 'button'"));
                    return;
                }
                Json::Value body;
                body["button"] = args["button"];
                ResolveAndForward(args, "POST", "/mouse/" + action, &body, caller,
                                  "Mouse " + action + ": " + args["button"].asString(), done);
                return;
            }
            if (action == "buttons")
            {
                if (!args.isMember("pressed"))
                {
                    done(ToolResult::Error("buttons requires 'pressed'"));
                    return;
                }
                Json::Value body;
                body["pressed"] = args["pressed"];
                ResolveAndForward(args, "POST", "/mouse/buttons", &body, caller, "Mouse buttons set", done);
                return;
            }
            if (action == "wheel")
            {
                if (!args.isMember("steps"))
                {
                    done(ToolResult::Error("wheel requires 'steps'"));
                    return;
                }
                Json::Value body;
                body["steps"] = args["steps"];
                ResolveAndForward(args, "POST", "/mouse/wheel", &body, caller, "Mouse wheel moved", done);
                return;
            }
            if (action == "click")
            {
                if (!args.isMember("button"))
                {
                    done(ToolResult::Error("click requires 'button'"));
                    return;
                }
                Json::Value clickBody;
                clickBody["button"] = args["button"];
                if (args.isMember("frames")) clickBody["frames"] = args["frames"];
                const std::string okText = "Mouse click: " + args["button"].asString();

                if (!args.isMember("dx") && !args.isMember("dy"))
                {
                    ResolveAndForward(args, "POST", "/mouse/click", &clickBody, caller, okText, done);
                    return;
                }

                // Pre-move then click, in order; the click is skipped if the move fails. A pre-move beyond
                // -127..127 glides: the click queues behind the glide and lands where it ended
                Json::Value moveBody;
                moveBody["dx"] = args.isMember("dx") ? args["dx"] : Json::Value(0);
                moveBody["dy"] = args.isMember("dy") ? args["dy"] : Json::Value(0);
                const auto beyondMove = [](const Json::Value& v) { return v.isInt() && (v.asInt() > 127 || v.asInt() < -127); };
                const std::string moveSuffix = beyondMove(moveBody["dx"]) || beyondMove(moveBody["dy"]) ? "/mouse/glide" : "/mouse/move";

                TargetResolver::ResolveFromArgs(
                    args, caller, [&caller, moveBody, moveSuffix, clickBody, okText, done](bool ok, const std::string& idOrError) {
                        if (!ok)
                        {
                            done(ToolResult::Error(idOrError));
                            return;
                        }
                        const std::string id = idOrError;

                        // Each step records its response under its name; a failure records
                        // the HTTP status and body under "failed" and stops the series.
                        auto makeStep = [&caller, id](const std::string& name, const std::string& suffix, Json::Value body) -> SeriesStep {
                            auto bodyHolder = std::make_shared<Json::Value>(std::move(body));
                            return [&caller, id, name, suffix, bodyHolder](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("POST", Endpoint(id, suffix), bodyHolder.get(), [bodyHolder, name, &acc, next](int status, Json::Value response) {
                                    if (status >= 200 && status < 300)
                                    {
                                        acc[name] = std::move(response);
                                        next(true);
                                        return;
                                    }
                                    acc["failed"]["step"] = name;
                                    acc["failed"]["status"] = status;
                                    acc["failed"]["body"] = std::move(response);
                                    next(false);
                                });
                            };
                        };

                        std::vector<SeriesStep> steps;
                        steps.push_back(makeStep("move", moveSuffix, moveBody));
                        steps.push_back(makeStep("click", "/mouse/click", clickBody));

                        RunSeries(std::move(steps), [done, okText, id](Json::Value acc) {
                            if (acc.isMember("failed"))
                            {
                                const Json::Value& failed = acc["failed"];
                                const int status = failed["status"].asInt();
                                if (status == 0)
                                {
                                    done(ToolResult::Error("WebAPI unreachable — is the emulator running with WebAPI enabled (port 8090)?"));
                                    return;
                                }
                                std::string text = "Mouse " + failed["step"].asString() + " failed: WebAPI returned HTTP " +
                                                   std::to_string(status);
                                const std::string details = DescribeErrorBody(failed["body"]);
                                if (!details.empty())
                                {
                                    text += ": " + details;
                                }
                                done(ToolResult::Error(text));
                                return;
                            }
                            done(ToolResult::Ok(okText + " (after pre-move) [target " + id + "]", std::move(acc)));
                        });
                    });
                return;
            }

            done(ToolResult::Error(UnknownValueText("action", action, MouseInputActions())));
        });
}

/// endregion </mouse_input>

/// region <joystick_input>

namespace
{

/// The joystick_input actions: the schema enum and the unknown-action answer read this one list
const std::vector<std::string>& JoystickInputActions()
{
    static const std::vector<std::string> actions = {"press", "release", "set", "tap", "status"};
    return actions;
}

} // namespace

void RegisterJoystickInput(ToolRegistry& registry)
{
    Json::Value schema;
    schema["type"] = "object";
    schema["properties"]["action"]["type"] = "string";
    SetSchemaEnum(schema["properties"]["action"], JoystickInputActions());
    schema["properties"]["action"]["description"] =
        "Kempston joystick (reads at IN #1F on the machines whose board decodes it: Pentagon, Scorpion, Profi, ZX-Evo "
        "BaseConf, TS-Conf, Sprinter, Next; not the 48K / 128K / +2 / +2A / +3 or the ATM Turbo 2+). 'press' holds buttons, 'release' lets them go, "
        "'set' makes exactly the given buttons (or state byte) held, 'tap' presses for N frames then releases. Input is "
        "applied immediately; call control_execution run_frames to let the program react. On a machine without the "
        "built-in port the stick is read at #1F only with the card: emulator_manage action=slots_plug slot=edge.1 "
        "card=kempston (48K / 128K / +2 / +2A / +3; a slot change restarts the machine with a new id). 'status' says "
        "whether #1F is decoded right now (port_decoded, port_source board | card) and whether the Kempston mouse is on "
        "(kempston_mouse_feature / kempston_mouse_fitted): the mouse is on by default and answers #FADF / #FBDF / #FFDF, "
        "so a game that reads its stick at #DF gets the mouse; emulator_manage action=feature name=kempstonmouse "
        "enabled=false frees those ports.";
    schema["properties"]["target"]["type"] = "string";
    schema["properties"]["target"]["default"] = "auto";
    Json::Value nameEnum(Json::arrayValue);
    for (const char* button : {"up", "down", "left", "right", "fire", "b5", "b6", "b7"})
    {
        nameEnum.append(button);
    }
    schema["properties"]["buttons"]["oneOf"][0]["type"] = "string";
    schema["properties"]["buttons"]["oneOf"][1]["type"] = "array";
    schema["properties"]["buttons"]["oneOf"][1]["items"]["type"] = "string";
    schema["properties"]["buttons"]["oneOf"][1]["items"]["enum"] = nameEnum;
    schema["properties"]["buttons"]["description"] =
        "Button names: one string ('up+fire', 'up,fire') or an array. Required for press / release / tap; for 'set' it is the "
        "exact held set ([] = none)";
    schema["properties"]["state"]["type"] = "integer";
    schema["properties"]["state"]["minimum"] = 0;
    schema["properties"]["state"]["maximum"] = 255;
    schema["properties"]["state"]["description"] =
        "Raw device byte for 'set' (active high: right 1, left 2, down 4, up 8, fire 0x10, D5..D7 free)";
    schema["properties"]["frames"]["type"] = "integer";
    schema["properties"]["frames"]["minimum"] = 1;
    schema["properties"]["frames"]["default"] = 2;
    schema["properties"]["frames"]["description"] = "Hold time for 'tap'";
    schema["properties"]["connector"]["type"] = "string";
    schema["properties"]["connector"]["description"] =
        "Any joystick connector instead of the Kempston joystick (sinclair-1, keyjoy.1, next.left, fuller; see the "
        "controllers tool): press / release / set go to its device; tap and status are Kempston only";
    schema["required"].append("action");

    registry.Register(
        "joystick_input",
        "Send Kempston joystick input to the emulator: press / release buttons, set the exact held set or state byte, tap "
        "for N frames, status (device byte, fitted / wired, host keys). Values are forwarded as-is; the WebAPI validates "
        "names and ranges and warns when the machine has no Kempston interface (48K, 128K, +2, +2A, +3, ATM): the warning "
        "names the slot card `kempston` and the emulator_manage slots_plug call that fits it (slot=edge.1 card=kempston). "
        "The Kempston mouse (on by default, ports #FADF / #FBDF / #FFDF) is switched off with emulator_manage "
        "action=feature name=kempstonmouse enabled=false.",
        std::move(schema),
        [](const Json::Value& args, IApiCaller& caller, ToolCallback done, const ProgressFn&) {
            std::string action = args["action"].asString();
            // 'get' reads like the other tools' read action: the status
            if (action == "get")
                action = "status";

            if (args.isMember("connector"))
            {
                // A connector's device through ControllerControl's input verb (the controllers tool's input)
                if (action != "press" && action != "release" && action != "set")
                {
                    done(ToolResult::Error(action + " takes no connector: press, release or set"));
                    return;
                }
                if (!args.isMember("buttons"))
                {
                    done(ToolResult::Error(action + " with a connector requires 'buttons'"));
                    return;
                }
                Json::Value body;
                body[action] = args["buttons"];
                ResolveAndForward(args, "POST", "/controllers/" + args["connector"].asString() + "/input", &body, caller,
                                  "Joystick " + action + " on " + args["connector"].asString(), done);
                return;
            }

            if (action == "status")
            {
                // The port facts first (ports_text: is #1F decoded, is the Kempston mouse on), then every field
                ResolveAndForward(args, "GET", "/joystick", nullptr, caller, "Joystick status", [done](ToolResult result) {
                    if (!result.isError && result.structured.isObject())
                    {
                        Json::Value fields = result.structured;
                        if (const std::string ports = fields.get("ports_text", "").asString(); !ports.empty())
                        {
                            result.text += "\n" + ports;
                            fields.removeMember("ports_text");  // said once, in full
                        }
                        result.text += "\n" + FlatFields(fields);
                    }
                    done(std::move(result));
                });
                return;
            }
            if (action == "press" || action == "release" || action == "tap")
            {
                if (!args.isMember("buttons"))
                {
                    done(ToolResult::Error(action + " requires 'buttons'"));
                    return;
                }
                Json::Value body;
                body["buttons"] = args["buttons"];
                if (action == "tap" && args.isMember("frames"))
                {
                    body["frames"] = args["frames"];
                }
                ResolveAndForward(args, "POST", "/joystick/" + action, &body, caller, "Joystick " + action, done);
                return;
            }
            if (action == "set")
            {
                if (!args.isMember("state") && !args.isMember("buttons"))
                {
                    done(ToolResult::Error("set requires 'state' or 'buttons'"));
                    return;
                }
                Json::Value body;
                if (args.isMember("state"))
                {
                    body["state"] = args["state"];
                }
                else
                {
                    body["buttons"] = args["buttons"];
                }
                ResolveAndForward(args, "POST", "/joystick/set", &body, caller, "Joystick state set", done);
                return;
            }

            done(ToolResult::Error(UnknownValueText("action", action, JoystickInputActions())));
        });
}

/// endregion </joystick_input>

} // namespace mcp
