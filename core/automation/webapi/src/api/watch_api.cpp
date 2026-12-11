// Frame watches on the WebAPI (docs/inprogress/2026-11-03-run-until-watches): run_until (a direct run until a
// frame-end condition, a screen text, a screen change / stillness or a game event holds) and the armed watches of a
// running machine. The verbs and reports are core framewatch's (the CLI, Lua, Python and MCP say the same); every
// route is also a WebSocket call, and an armed watch's hit is pushed as watch_hit on debug.events
// (debug-event-hub.cpp)

#include "../common/longcallpool.h"
#include "../common/session_helper.h"
#include "../common/statenode_json.h"
#include "../emulator_api.h"

#include <debugger/plan/plancontrol.h>
#include <debugger/watch/framewatch.h>
#include <emulator/state/statenodejson.h>
#include <emulator/emulator.h>
#include <emulator/emulatorcontext.h>
#include <emulator/emulatormanager.h>
#include <emulator/execution/runcontrol.h>

using namespace drogon;

namespace api
{
namespace v1
{

extern void addCorsHeaders(HttpResponsePtr& resp);

namespace
{
void Reply(std::function<void(const HttpResponsePtr&)>& callback, const Json::Value& body, int status)
{
    auto resp = HttpResponse::newHttpJsonResponse(body);
    resp->setStatusCode(static_cast<HttpStatusCode>(status));
    addCorsHeaders(resp);
    callback(resp);
}

void BadRequest(std::function<void(const HttpResponsePtr&)>& callback, const std::string& message)
{
    Json::Value error;
    error["error"] = "Bad Request";
    error["message"] = message;
    Reply(callback, error, 400);
}

std::shared_ptr<Emulator> EmulatorOrError(const std::string& id, std::function<void(const HttpResponsePtr&)>& callback)
{
    auto* manager = EmulatorManager::GetInstance();
    std::shared_ptr<Emulator> emulator = manager ? manager->GetEmulator(id) : nullptr;
    if (!emulator)
    {
        Json::Value error;
        error["error"] = "Not Found";
        error["message"] = "Emulator with specified ID not found";
        Reply(callback, error, 404);
    }
    return emulator;
}

/// The body's members as the core's options: strings as they are, numbers in decimal, booleans true / false. False
/// with `error` for a nested value
bool OptionsFromBody(const HttpRequestPtr& req, std::vector<std::pair<std::string, std::string>>& options,
                     std::string& error)
{
    auto json = req->getJsonObject();
    if (!json || !json->isObject())
    {
        error = "Body: a JSON object, e.g. {\"text\": \"PRESS\", \"max_frames\": 500}";
        return false;
    }
    for (const std::string& key : json->getMemberNames())
    {
        const Json::Value& value = (*json)[key];
        if (value.isBool())
            options.emplace_back(key, value.asBool() ? "true" : "false");
        else if (value.isUInt64())
            options.emplace_back(key, std::to_string(value.asUInt64()));
        else if (value.isString())
            options.emplace_back(key, value.asString());
        else if (value.isArray() && key == "keys")
        {
            // A key schedule as a list of items ("10:p*20", "40:o*30"), as POST /keyboard/schedule takes it
            std::string items;
            for (const Json::Value& item : value)
            {
                if (!item.isString())
                {
                    error = "'keys': strings like \"10:p*20\"";
                    return false;
                }
                items += (items.empty() ? "" : ", ") + item.asString();
            }
            options.emplace_back(key, items);
        }
        else
        {
            error = "'" + key + "': a string, a non-negative number or a boolean";
            return false;
        }
    }
    return true;
}

void ReplyOutcome(std::function<void(const HttpResponsePtr&)>& callback, const framewatch::Outcome& outcome)
{
    Json::Value body = StateNodeToJson(outcome.body);
    body["text"] = outcome.text;
    Reply(callback, body, outcome.status);
}
}  // namespace

/// @brief POST /api/v1/emulator/{id}/run_until - body {if?, text?, screen? (changed | stable), stable_frames?, event?,
/// match? (any | all), max_frames? (1..200000, default 3000), breakpoints?, keys? (a key schedule played from the
/// first frame, a string or a list), record? (start a TTD recording first)}: whole frames until the rules hold at a
/// frame end; answers {met, outcome (met | budget | breakpoint | aborted), frames, frame, pc, ttd_frame?, ms, hit?:
/// {frame, reasons, text_line?, stable_for?, event_fires?}, text, state, stop}. A long call (LongCallPool)
void EmulatorAPI::runUntil(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                           const std::string& id) const
{
    auto answer = std::make_shared<std::function<void(const HttpResponsePtr&)>>(std::move(callback));
    LongCallPool::Instance().Run([req, answer, id]() {
        std::shared_ptr<Emulator> emulator = EmulatorOrError(id, *answer);
        if (!emulator)
            return;
        std::vector<std::pair<std::string, std::string>> options;
        std::string error;
        framewatch::Spec spec;
        unsigned maxFrames = 0;
        bool breakpoints = false;
        framewatch::RunSetup setup;
        if (!OptionsFromBody(req, options, error) ||
            !framewatch::RunOptions(options, spec, maxFrames, breakpoints, setup, error))
        {
            BadRequest(*answer, error);
            return;
        }
        const execution::RunReply reply = execution::RunControl(emulator).RunUntil(
            webapi_session::RequesterOf(req, emulator->GetContext()), spec, maxFrames, breakpoints, setup);
        Json::Value body = reply.status == execution::RunReply::Status::Revoked ? webapi_session::RevokedBody()
                                                                                : StateNodeToJson(reply.body);
        if (!reply.Ok() && reply.status != execution::RunReply::Status::Revoked)
        {
            body["error"] = reply.error;
            body["message"] = reply.message;
        }
        Reply(*answer, body, reply.HttpStatus());
    });
}

namespace
{
/// POST /plan/run and /plan/validate: body {plan: {...}} or {path: "plan.json"}, out? (run: the report's JSON is
/// also written there). The plan runs on a long-call worker; the answer is the report (plan.h)
void PlanCall(const HttpRequestPtr& req, std::shared_ptr<std::function<void(const HttpResponsePtr&)>> answer,
              const std::string& id, bool validateOnly)
{
    LongCallPool::Instance().Run([req, answer, id, validateOnly]() {
        std::shared_ptr<Emulator> emulator = EmulatorOrError(id, *answer);
        if (!emulator)
            return;
        auto json = req->getJsonObject();
        if (!json || !json->isObject() || (json->isMember("plan") == json->isMember("path")))
        {
            BadRequest(*answer, "Body: {\"plan\": {\"version\": 1, \"steps\": [...]}} or {\"path\": \"plan.json\"}");
            return;
        }
        std::string text;
        if (json->isMember("plan"))
        {
            if (!(*json)["plan"].isObject())
            {
                BadRequest(*answer, "'plan': a JSON object {\"version\": 1, \"steps\": [...]}");
                return;
            }
            text = StateNodeToJsonText(JsonToStateNode((*json)["plan"]));
        }
        else
        {
            if (!(*json)["path"].isString())
            {
                BadRequest(*answer, "'path': a file path");
                return;
            }
            text = (*json)["path"].asString();
            // A path that starts with '{' would read as JSON: say it is a file
            if (!text.empty() && text[0] == '{')
                text = "./" + text;
        }
        const std::string out = json->isMember("out") && (*json)["out"].isString() ? (*json)["out"].asString() : "";
        const execution::Requester requester = webapi_session::RequesterOf(req, emulator->GetContext());
        const plan::ControlOutcome outcome = plan::Control(emulator.get(), text, validateOnly, out, &requester);
        Json::Value body = StateNodeToJson(outcome.body);
        body["text"] = outcome.text;
        if (outcome.status != 200)
            body["code"] = outcome.code;
        Reply(*answer, body, outcome.status);
    });
}
}  // namespace

/// @brief POST /api/v1/emulator/{id}/plan/run - body {plan: {version, steps} | path, out?}: runs the test plan on the
/// paused machine (docs/inprogress/2026-12-10-inspeccy-borrowings/02-test-plans.md): 200 with the report {ok,
/// completed_steps, tstates, frames, observations, artifacts, failed_step?, failure?, text}; 400 an invalid plan
/// (nothing ran), 404, 409 running or run control held
void EmulatorAPI::planRun(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                          const std::string& id) const
{
    PlanCall(req, std::make_shared<std::function<void(const HttpResponsePtr&)>>(std::move(callback)), id, false);
}

/// @brief POST /api/v1/emulator/{id}/plan/validate - body as plan/run: parses and checks the plan against the
/// machine, runs nothing: 200 {ok, valid, steps, expanded_steps, text}; 400 with the first error
void EmulatorAPI::planValidate(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                               const std::string& id) const
{
    PlanCall(req, std::make_shared<std::function<void(const HttpResponsePtr&)>>(std::move(callback)), id, true);
}

/// @brief GET /api/v1/emulator/{id}/watches - {count, watches: [{id, label?, spec, then, once, armed_frame, hits,
/// last_hit?, error?}], text}
void EmulatorAPI::getWatches(const HttpRequestPtr& /*req*/, std::function<void(const HttpResponsePtr&)>&& callback,
                             const std::string& id) const
{
    std::shared_ptr<Emulator> emulator = EmulatorOrError(id, callback);
    if (emulator)
        ReplyOutcome(callback, framewatch::ListWatches(emulator->GetContext()));
}

/// @brief POST /api/v1/emulator/{id}/watches - body {if?, text?, screen?, stable_frames?, event?, match?, label?,
/// then? (pause | notify), once? (default true)}: arms a watch checked at every frame end of the running machine:
/// 201 {id, watch, text}; 400 a bad spec or 16 armed
void EmulatorAPI::addWatch(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                           const std::string& id) const
{
    std::shared_ptr<Emulator> emulator = EmulatorOrError(id, callback);
    if (!emulator)
        return;
    std::vector<std::pair<std::string, std::string>> options;
    std::string error;
    if (!OptionsFromBody(req, options, error))
    {
        BadRequest(callback, error);
        return;
    }
    ReplyOutcome(callback, framewatch::AddWatch(emulator->GetContext(), options));
}

/// @brief DELETE /api/v1/emulator/{id}/watches/{watch} - one watch by id, or "all": {removed: [ids], text}; 404 unknown
void EmulatorAPI::removeWatch(const HttpRequestPtr& /*req*/, std::function<void(const HttpResponsePtr&)>&& callback,
                              const std::string& id, const std::string& watch) const
{
    std::shared_ptr<Emulator> emulator = EmulatorOrError(id, callback);
    if (emulator)
        ReplyOutcome(callback, framewatch::RemoveWatch(emulator->GetContext(), watch));
}

}  // namespace v1
}  // namespace api
