// MCP dispatcher implementation — see mcp-dispatcher.h

#include "mcp-dispatcher.h"

#include "mcp-compact.h"

#include "mcp-protocol.h"
#include "mcp-resources.h"
#include "mcp-sse.h"

#include "../../common/answerbudget.h"  // max_chars (header only)

#include <algorithm>
#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace mcp
{

/// region <McpDispatcher>

namespace
{

/// Short agent-facing briefing returned by initialize
/// The agent entry (agent efficiency R2): what a session needs before its first call, kept short - the client sends
/// it with every request. The recipes (.recipe/README.md) carry the rest, one file per task
const char* const kServerInstructions =
    "Unreal-NG ZX Spectrum emulator. Any tool answers its documentation instead of running: help=true, or "
    "help='<action>' for one action and its arguments. target:'auto' picks the only machine.\n"
    "Start: emulator_manage preset (model 48k / 128k / pentagon ...; the machine is PAUSED at frame 0), then "
    "load_software with an ABSOLUTE path (a relative one is taken from the emulator's folder, not yours) (snapshots, "
    "tapes, disks; autostart:true types LOAD \"\" for a tape - emulator_manage feature "
    "fasttape on before it loads the tape fast - and boots drive A for a disk). "
    "control_execution run_frames runs N frames (50 = 1 s) and pauses; real-time input (type_input) needs "
    "control_execution resume first. inspect_state with no aspects = registers, disassembly and the screen as text "
    "(OCR); aspects add memory, audio_ay, fdc, ttd and more. type_input type with tokenized:true enters one BASIC line "
    "(ENTER not pressed: tap ENTER); a whole program: invoke_api POST /api/v1/emulator/{id}/basic/inject "
    "{program} (works on a paused machine), then resume and POST /basic/run {command:'RUN', wait_report:true}. search_api + invoke_api reach every WebAPI route "
    "(tape blocks GET /tape, a disk's catalog GET /disk/A/catalog).\n"
    "Debugging: record a run past the failure in one call, control_execution run_until record:true "
    "keys:'10:p*20, 40:o*30' (game input: key after F frames, held H) condition:'M(#816B) = 0' max_frames; then "
    "find_event / find_last (who wrote an address), cause_chain (why a byte or register holds its value), "
    "backtrace, memory_at, seek. Patch with memory_access, prove with the same one run_until (keys and a "
    "frame-end condition: it stops where the condition first holds or says it never did) and one look at the "
    "result. release_all, a reset and a load drop a queued key schedule.\n"
    "Resources: unreal://keyboard-layout, unreal://basic-reference, unreal://z80-isa, unreal://trdos-commands, "
    "unreal://memory-map. Sessions: control_execution take_control / release_control; if a call answers "
    "revoked_by_user, the user took control back: stop, do not retry, ask the user.";

/// The caller a tool handler gets for one call: forwards to the real one and runs every answer callback inside a
/// try, so an exception thrown while the handler reads an answer (or an argument it reads only then) ends the call
/// with an error instead of the client's event loop. Kept alive by the callbacks it wraps
class GuardedCaller : public IApiCaller, public std::enable_shared_from_this<GuardedCaller>
{
public:
    GuardedCaller(IApiCaller& inner, std::function<void(const std::string&)> fail) : _inner(inner), _fail(std::move(fail)) {}

    void Call(const std::string& method, const std::string& path, const Json::Value* body, ApiCallback callback) override
    {
        _inner.Call(method, path, body, Guard(std::move(callback)));
    }

    void CallRaw(const std::string& method, const std::string& path, const std::vector<uint8_t>& body,
                 const std::map<std::string, std::string>& headers, ApiCallback callback) override
    {
        _inner.CallRaw(method, path, body, headers, Guard(std::move(callback)));
    }

    void SetSession(const std::string& sessionId) override { _inner.SetSession(sessionId); }
    std::string Session() const override { return _inner.Session(); }
    bool TakeRevoked() override { return _inner.TakeRevoked(); }
    std::string TakeImplicitAdvice() override { return _inner.TakeImplicitAdvice(); }

private:
    ApiCallback Guard(ApiCallback callback)
    {
        return [self = shared_from_this(), callback = std::move(callback)](int status, Json::Value body) {
            try
            {
                callback(status, std::move(body));
            }
            catch (const std::exception& e)
            {
                self->_fail(e.what());
            }
        };
    }

    IApiCaller& _inner;
    std::function<void(const std::string&)> _fail;
};

/// Largest structuredContent echoed into content[] as text; a larger one is cut with a note (the full body stays in
/// structuredContent)
constexpr size_t kStructuredEchoLimit = 64 * 1024;

/// The structuredContent as compact JSON text for content[] (response_format "json"): MCP (2025-06-18, Structured
/// Content) has a tool returning structured content also return it serialized in a TextContent block. Clients that hand
/// the model only content[] (claude.ai connectors) see the text summary otherwise. A picture sent as an image block is
/// not repeated as base64 text
std::string EchoStructured(const Json::Value& structured, const std::string& imageData)
{
    Json::StreamWriterBuilder builder;
    builder["indentation"] = "";
    builder["emitUTF8"] = true;
    std::string json;
    if (!imageData.empty() && structured.isObject() && structured.get("data", "").asString() == imageData)
    {
        Json::Value copy = structured;
        copy["data"] = "[base64 picture: see the image content block]";
        json = Json::writeString(builder, copy);
    }
    else
    {
        json = Json::writeString(builder, structured);
    }
    if (json.size() > kStructuredEchoLimit)
    {
        const size_t total = json.size();
        size_t cut = kStructuredEchoLimit;
        while (cut > 0 && (static_cast<unsigned char>(json[cut]) & 0xC0) == 0x80)
            --cut;   // never split a UTF-8 sequence
        json.resize(cut);
        json += "\n... [truncated: " + std::to_string(total) + " bytes of JSON, first " +
                std::to_string(cut) + " shown; ask for a narrower range]";
    }
    return json;
}

} // namespace

McpDispatcher::McpDispatcher(std::unique_ptr<ToolRegistry> registry)
    : _registry(std::move(registry))
{
}

void McpDispatcher::Dispatch(const Json::Value& request, IApiCaller& caller, ResponseCallback done)
{
    Dispatch(request, caller, std::move(done), NotifyCallback());
}

void McpDispatcher::Dispatch(const Json::Value& request, IApiCaller& caller, ResponseCallback done,
                             const NotifyCallback& notify)
{
    // Batching was removed in the 2025-03-26 revision of the spec
    if (!request.isObject())
    {
        done(MakeRpcError(Json::Value(), kInvalidRequest,
                          "Invalid Request: expected a single JSON-RPC object, batching is not supported"));
        return;
    }

    const bool hasId = request.isMember("id");
    const Json::Value id = hasId ? request["id"] : Json::Value();

    // Request-shape validation per JSON-RPC 2.0
    if (request.get("jsonrpc", "").asString() != "2.0" || !request.isMember("method") || !request["method"].isString())
    {
        done(MakeRpcError(id, kInvalidRequest, "Invalid Request: expected jsonrpc \"2.0\" and a string method"));
        return;
    }

    // Notifications never receive a response; every notification is a no-op
    // (notifications/initialized is the only one clients normally send)
    if (!hasId)
    {
        done(Json::Value());
        return;
    }

    const std::string method = request["method"].asString();
    const Json::Value& params = request.isMember("params") && request["params"].isObject()
                                    ? request["params"]
                                    : Json::Value::nullSingleton();

    if (method == "initialize")
    {
        Json::Value result;
        const std::string clientVersion = params.get("protocolVersion", "").asString();
        if (params.isMember("clientInfo") && params["clientInfo"].isObject())
        {
            std::string name = params["clientInfo"].get("name", "").asString();
            const std::string version = params["clientInfo"].get("version", "").asString();
            if (!version.empty())
                name += " " + version;
            std::lock_guard<std::mutex> lock(_clientMutex);
            _clientName = name;
        }
        result["protocolVersion"] = IsSupportedProtocolVersion(clientVersion) ? clientVersion : std::string(kProtocolVersion);

        Json::Value tools;
        tools["listChanged"] = false;
        Json::Value resources;
        resources["subscribe"] = false;
        resources["listChanged"] = false;
        result["capabilities"]["tools"] = tools;
        result["capabilities"]["resources"] = resources;

        Json::Value serverInfo;
        serverInfo["name"] = kServerName;
        serverInfo["version"] = kServerVersion;
        result["serverInfo"] = serverInfo;
        result["instructions"] = kServerInstructions;

        done(MakeRpcResult(id, std::move(result)));
        return;
    }

    if (method == "ping")
    {
        done(MakeRpcResult(id, Json::Value(Json::objectValue)));
        return;
    }

    if (method == "tools/list")
    {
        Json::Value result;
        result["tools"] = _registry->ToolListJson();
        done(MakeRpcResult(id, std::move(result)));
        return;
    }

    if (method == "tools/call")
    {
        const std::string name = params.get("name", "").asString();
        const ToolDefinition* tool = _registry->Find(name);
        if (!tool)
        {
            done(MakeRpcError(id, kInvalidParams, "Unknown tool: " + name));
            return;
        }
        if (_toolCallObserver)
        {
            const Json::Value& arguments = params["arguments"];
            const bool hasAction = arguments.isObject() && arguments.isMember("action") && arguments["action"].isString();
            _toolCallObserver(name, hasAction ? arguments["action"].asString() : std::string());
        }

        // Tool execution problems are reported through the tool result
        // (isError: true), never as JSON-RPC errors, per the MCP spec
        static const Json::Value kEmptyArguments(Json::objectValue);
        const Json::Value& arguments =
            params.isMember("arguments") && params["arguments"].isObject() ? params["arguments"] : kEmptyArguments;

        // Progress plumbing: the client opts in per-request via
        // params._meta.progressToken (copied — `params` does not outlive this
        // call). Without a token or notify sink the tool gets a no-op sink.
        ProgressFn progress;
        if (notify && params.isMember("_meta") && params["_meta"].isObject() &&
            params["_meta"].isMember("progressToken"))
        {
            auto token = std::make_shared<Json::Value>(params["_meta"]["progressToken"]);
            progress = [notify, token](double value, double total, const std::string& message) {
                notify(MakeProgressNotification(*token, value, total, message));
            };
        }
        else
        {
            progress = [](double, double, const std::string&) {};
        }

        // Tool handlers start asynchronous work and return immediately; the
        // request object backing `params` does not outlive this call. Keep a
        // copy of the arguments alive until the result callback fires so that
        // handlers may safely capture `args` by reference in callback chains.
        auto argumentsCopy = std::make_shared<Json::Value>(arguments);
        bool replyJson = false;
        if (argumentsCopy->isObject() && argumentsCopy->isMember(kResponseFormatArg))
        {
            const Json::Value format = (*argumentsCopy)[kResponseFormatArg];
            argumentsCopy->removeMember(kResponseFormatArg);
            if (!format.isString() || (format.asString() != "text" && format.asString() != "json"))
            {
                // A tool error, not a JSON-RPC one: the model reads it and corrects the call
                Json::Value payload;
                Json::Value text;
                text["type"] = "text";
                text["text"] = std::string(kResponseFormatArg) + " must be \"text\" or \"json\"";
                payload["content"].append(text);
                payload["isError"] = true;
                done(MakeRpcResult(id, std::move(payload)));
                return;
            }
            replyJson = format.asString() == "json";
        }
        // structuredContent: a program asks for it (params._meta "unreal/structured"), or response_format "json"
        const bool wantStructured =
            replyJson || (params.isMember("_meta") && params["_meta"].isObject() &&
                          params["_meta"].get(kStructuredMeta, false).isBool() &&
                          params["_meta"].get(kStructuredMeta, false).asBool());
        // max_chars (answer budgets): the whole answer fitted after the tool ran; a bad one refused before it runs
        size_t budget = 0;
        if (argumentsCopy->isObject() && argumentsCopy->isMember(answer_budget::kArg))
        {
            std::string why;
            const bool good = answer_budget::Parse((*argumentsCopy)[answer_budget::kArg], budget, why);
            argumentsCopy->removeMember(answer_budget::kArg);
            if (!good)
            {
                Json::Value payload;
                Json::Value text;
                text["type"] = "text";
                text["text"] = why;
                payload["content"].append(text);
                payload["isError"] = true;
                done(MakeRpcResult(id, std::move(payload)));
                return;
            }
        }
        // help: the tool's documentation (the compact listing leaves it out), answered instead of running the tool.
        // action "help" (with help or topic naming the subject) is taken the same way: agents try it first
        // (read through a const view: operator[] on the copy would add the members it looks for)
        if (argumentsCopy->isObject() && argumentsCopy->isMember(compact::kHelpArg) &&
            (*argumentsCopy)[compact::kHelpArg].isBool() && !(*argumentsCopy)[compact::kHelpArg].asBool())
            argumentsCopy->removeMember(compact::kHelpArg);
        const Json::Value& view = *argumentsCopy;
        const bool helpAsAction = view.isObject() && view.isMember("action") && view["action"].isString() &&
                                  view["action"].asString() == compact::kHelpArg;
        if (view.isObject() && (view.isMember(compact::kHelpArg) || helpAsAction))
        {
            const Json::Value& asked = view[compact::kHelpArg];
            std::string topic = asked.isString() ? asked.asString() : std::string();
            if (topic.empty() && helpAsAction && view.isMember("topic") && view["topic"].isString())
                topic = view["topic"].asString();
            if (topic.empty() && !helpAsAction && view.isMember("action") && view["action"].isString())
                topic = view["action"].asString();
            if (topic == "true")
                topic.clear();
            Json::Value payload;
            Json::Value text;
            text["type"] = "text";
            text["text"] = compact::Help(*tool, topic);
            payload["content"].append(text);
            done(MakeRpcResult(id, std::move(payload)));
            return;
        }
        // An argument the schema does not name is a typo ("addr" for "address"): ignored, it would leave the tool's
        // default in place and answer something that looks right (a read from 0). Names starting with '_' are internal;
        // 'target' is taken by every tool (agents send target "auto" everywhere, a tool without a machine ignores it)
        // Presentation flags agents carry over from other tools ("text": true, "format": "text") ask for what every
        // answer already is, text: dropped with a note instead of a refusal and a retry
        const Json::Value& properties = tool->inputSchema["properties"];
        auto ignoredNote = std::make_shared<std::string>();
        if (argumentsCopy->isObject() && properties.isObject())
        {
            for (const char* flag : {"text", "format", "verbose", "pretty"})
            {
                if (!argumentsCopy->isMember(flag) || properties.isMember(flag) || (*argumentsCopy)[flag].isObject() ||
                    (*argumentsCopy)[flag].isArray())
                    continue;
                argumentsCopy->removeMember(flag);
                *ignoredNote += std::string(ignoredNote->empty() ? "(ignored '" : ", '") + flag + "'";
            }
            if (!ignoredNote->empty())
                *ignoredNote += ": answers are text already; response_format \"json\" gives JSON)";
            for (const std::string& key : argumentsCopy->getMemberNames())
            {
                if (key.empty() || key[0] == '_' || key == "target" || properties.isMember(key))
                    continue;
                Json::Value payload;
                Json::Value text;
                text["type"] = "text";
                text["text"] = name + ": unknown argument '" + key + "' (nearest: " +
                               compact::NearestNames(key, properties) + "; help=true lists them all)";
                payload["content"].append(text);
                payload["isError"] = true;
                done(MakeRpcResult(id, std::move(payload)));
                return;
            }
        }
        // The session's client name: take_control, and emulator_manage preset (it takes control of its new machine)
        if ((name == "control_execution" || name == "emulator_manage") && argumentsCopy->isObject() &&
            !argumentsCopy->isMember("_mcp_client"))
        {
            std::lock_guard<std::mutex> lock(_clientMutex);
            if (!_clientName.empty())
                (*argumentsCopy)["_mcp_client"] = _clientName;
        }
        // The answer of the call, once: a handler's own done, or the guard's error when a handler threw in one of its
        // asynchronous callbacks (whichever comes first)
        auto finish = std::make_shared<ToolCallback>([argumentsCopy, id, done, &caller, replyJson, wantStructured, budget,
                                                      ignoredNote](ToolResult result) {
                // The user took control back at the GUI during this call (execution arbiter design §6a): whatever the
                // tool made of the 409, the agent gets the one answer - stop, do not retry, ask the user
                if (caller.TakeRevoked())
                    result = ToolResult::Error(
                        "revoked_by_user: the user took control of the emulator back (at its GUI or from a companion); "
                        "your automation session has ended. Stop. Do not retry this call and do not take control again "
                        "(control_execution take_control) without asking the user first.");
                // The gate opened a session for this call: advise the agent to take control explicitly (once)
                if (const std::string advice = caller.TakeImplicitAdvice(); !advice.empty())
                    result.text += "\n\n" + advice;
                if (!ignoredNote->empty())
                    result.text += "\n" + *ignoredNote;
                // An agent gets the text alone (see kStructuredMeta)
                if (!wantStructured)
                    result.structured = Json::Value();
                // The budget fits what the model reads: content[] (the text alone; with the JSON echo the text a third
                // and the JSON the rest) and, apart, structuredContent (the clients that read it read it instead)
                std::string echoText;
                if (budget > 0)
                {
                    const bool echo = replyJson && !result.structured.isNull();
                    result.text = answer_budget::FitText(result.text, echo ? budget / 3 : budget, budget);
                    if (!result.structured.isNull())
                    {
                        const size_t jsonBudget = echo ? std::max(budget - std::min(budget, answer_budget::Chars(result.text)),
                                                                  answer_budget::kMinChars / 2)
                                                       : budget;
                        result.structured = answer_budget::FitJson(result.structured, jsonBudget, nullptr, budget);
                        if (echo)
                            echoText = answer_budget::FitText(EchoStructured(result.structured, result.imageData),
                                                              jsonBudget, budget);
                    }
                }
                Json::Value payload;
                Json::Value text;
                text["type"] = "text";
                text["text"] = result.text;
                payload["content"].append(text);
                if (!result.imageData.empty() && !result.isError)
                {
                    Json::Value image;
                    image["type"] = "image";
                    image["data"] = result.imageData;
                    image["mimeType"] = result.imageMimeType;
                    payload["content"].append(image);
                }
                if (!result.structured.isNull())
                {
                    if (replyJson)
                    {
                        Json::Value echo;
                        echo["type"] = "text";
                        echo["text"] = budget > 0 ? echoText : EchoStructured(result.structured, result.imageData);
                        payload["content"].append(echo);
                    }
                    payload["structuredContent"] = result.structured;
                }
                if (result.isError)
                {
                    payload["isError"] = true;
                }
                done(MakeRpcResult(id, std::move(payload)));
            });
        auto answered = std::make_shared<std::atomic<bool>>(false);
        // A handler's WebAPI callbacks run later on the client's event loop, outside the try below: an exception
        // there (a jsoncpp type error on an argument such as depth "5") used to end that loop and wedge the server
        auto guarded = std::make_shared<GuardedCaller>(caller, [finish, answered](const std::string& what) {
            if (!answered->exchange(true))
                (*finish)(ToolResult::Error(std::string("Tool failed while processing its arguments or an answer: ") +
                                            what));
        });
        // The reply holds the guard: a handler may use its caller until it answers (timers, polling)
        ToolCallback reply = [finish, answered, guarded](ToolResult result) {
            if (!answered->exchange(true))
                (*finish)(std::move(result));
        };
        try
        {
            tool->handler(*argumentsCopy, *guarded, reply, progress);
        }
        catch (const std::exception& e)
        {
            // e.g. jsoncpp type errors from malformed argument values — report as
            // a tool execution error instead of killing the event-loop thread
            reply(ToolResult::Error(std::string("Tool crashed while processing arguments: ") + e.what()));
        }
        return;
    }

    if (method == "resources/list")
    {
        Json::Value result;
        result["resources"] = McpResources::ListJson();
        done(MakeRpcResult(id, std::move(result)));
        return;
    }

    if (method == "resources/read")
    {
        const std::string uri = params.get("uri", "").asString();
        if (uri.empty())
        {
            done(MakeRpcError(id, kInvalidParams, "Missing resource uri"));
            return;
        }

        McpResources::Read(uri, caller, [id, done](bool ok, Json::Value contents) {
            if (ok)
            {
                done(MakeRpcResult(id, std::move(contents)));
            }
            else
            {
                done(MakeRpcError(id, kInvalidParams, contents.asString()));
            }
        });
        return;
    }

    if (method == "prompts/list")
    {
        // Prompts capability is not advertised; an empty list keeps
        // generic clients happy
        Json::Value result;
        result["prompts"] = Json::Value(Json::arrayValue);
        done(MakeRpcResult(id, std::move(result)));
        return;
    }

    if (method == "prompts/get")
    {
        done(MakeRpcError(id, kInvalidParams, "Unknown prompt: this server exposes no prompts"));
        return;
    }

    done(MakeRpcError(id, kMethodNotFound, "Method not found: " + method));
}

/// endregion </McpDispatcher>

} // namespace mcp
