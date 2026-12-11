/// @file invariants_api.cpp
/// @brief WebAPI routes of the live invariants (docs/emulator/analysis/invariants.md):
///   POST /invariants/load        {file} | {rules: {version, rules: [...]} | "rule file text"}
///   GET  /invariants/list
///   POST /invariants/clear
///   GET  /invariants/violations?since=&limit=
///
/// Every route is one invariants::Execute operation (core/src/debugger/invariants/invariantcontrol.h): the checks, the
/// answer and its "text" are shared with the CLI, MCP, Lua and Python. A WebSocket `call` of a route runs the same
/// handler.

#include <drogon/HttpResponse.h>
#include <emulator/emulator.h>
#include <json/json.h>

#include <algorithm>
#include <string>

#include "../common/statenode_json.h"
#include "../emulator_api.h"
#include "debugger/invariants/invariantcontrol.h"
#include "emulator/state/statenodejson.h"

using namespace drogon;
using namespace api::v1;

namespace api
{
namespace v1
{

extern void addCorsHeaders(HttpResponsePtr& resp);

namespace
{
void RespondInvariantsError(HttpStatusCode status, const std::string& phrase, const std::string& message,
                            std::function<void(const HttpResponsePtr&)>& callback)
{
    Json::Value error;
    error["error"] = phrase;
    error["message"] = message;
    auto resp = HttpResponse::newHttpJsonResponse(error);
    resp->setStatusCode(status);
    addCorsHeaders(resp);
    callback(resp);
}
}  // namespace

void EmulatorAPI::invariantsOp(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                               const std::string& id, const std::string& op) const
{
    const auto& ops = invariants::Operations();
    if (std::find(ops.begin(), ops.end(), op) == ops.end())
    {
        RespondInvariantsError(HttpStatusCode::k404NotFound, "Not Found",
                               "no invariants route '" + op + "' (load, list, clear, violations)", callback);
        return;
    }
    const bool write = op == "load" || op == "clear";
    if (write && req->method() != drogon::Post)
    {
        RespondInvariantsError(HttpStatusCode::k405MethodNotAllowed, "Method Not Allowed", "invariants/" + op + " is a POST",
                               callback);
        return;
    }
    // the options: the query's parameters the operation takes, then the JSON body's members (rules may be the rule
    // document itself)
    invariants::Options options;
    for (const std::string& name : invariants::OptionsFor(op))
    {
        const std::string value = req->getParameter(name);
        if (!value.empty())
            options[name] = value;
    }
    if (auto json = req->getJsonObject(); json && json->isObject())
        for (const std::string& name : json->getMemberNames())
        {
            const Json::Value& v = (*json)[name];
            if (v.isNull())
                continue;
            if (name == "rules" && v.isObject())
            {
                options[name] = StateNodeToJsonText(JsonToStateNode(v));
                continue;
            }
            if (v.isObject() || v.isArray())
            {
                RespondInvariantsError(HttpStatusCode::k400BadRequest, "Bad Request",
                                       "'" + name + "' must be a number, a string or true / false", callback);
                return;
            }
            options[name] = v.isBool() ? (v.asBool() ? "true" : "false") : v.asString();
        }
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
    {
        RespondInvariantsError(HttpStatusCode::k404NotFound, "Not Found", "Emulator not found with ID: " + id, callback);
        return;
    }
    if (emulator->IsDestroying())
    {
        RespondInvariantsError(HttpStatusCode::k503ServiceUnavailable, "Service Unavailable", "Emulator is shutting down",
                               callback);
        return;
    }
    const invariants::Reply reply = invariants::Execute(*emulator, op, options);
    Json::Value body = StateNodeToJson(reply.ToValue());
    if (reply.Ok())
    {
        body["emulator_id"] = id;
        body["op"] = op;
    }
    auto resp = HttpResponse::newHttpJsonResponse(body);
    resp->setStatusCode(static_cast<HttpStatusCode>(reply.HttpStatus()));
    addCorsHeaders(resp);
    callback(resp);
}

}  // namespace v1
}  // namespace api
