/// @file peephole_api.cpp
/// @brief WebAPI routes of the peephole hints (docs/emulator/analysis/peephole.md):
///   POST /peephole/start   {max_sites?, replay?, reset?, profile?, min_ratio?}
///   POST /peephole/stop
///   POST /peephole/reset
///   GET  /peephole/status
///   GET  /peephole/report?top=&profile=&min_ratio=&smc=
///
/// Every route is one peephole::Execute operation (core/src/debugger/analyzers/peephole/peepholecontrol.h): the
/// checks, the answer and its "text" are shared with the CLI, MCP, Lua and Python. A WebSocket `call` of a route runs
/// the same handler.

#include <drogon/HttpResponse.h>
#include <emulator/emulator.h>
#include <json/json.h>

#include <algorithm>
#include <string>

#include "../common/statenode_json.h"
#include "../emulator_api.h"
#include "debugger/analyzers/peephole/peepholecontrol.h"

using namespace drogon;
using namespace api::v1;

namespace api
{
namespace v1
{

extern void addCorsHeaders(HttpResponsePtr& resp);

namespace
{
void RespondPeepholeError(HttpStatusCode status, const std::string& phrase, const std::string& message,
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

void EmulatorAPI::peepholeOp(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                             const std::string& id, const std::string& op) const
{
    const auto& ops = peephole::Operations();
    if (std::find(ops.begin(), ops.end(), op) == ops.end())
    {
        RespondPeepholeError(HttpStatusCode::k404NotFound, "Not Found",
                               "no peephole route '" + op + "' (start, stop, reset, status, report)", callback);
        return;
    }
    const bool write = op == "start" || op == "stop" || op == "reset";
    if (write && req->method() != drogon::Post)
    {
        RespondPeepholeError(HttpStatusCode::k405MethodNotAllowed, "Method Not Allowed", "peephole/" + op + " is a POST",
                               callback);
        return;
    }
    // the options: the query's parameters the operation takes, then the JSON body's members
    peephole::Options options;
    for (const std::string& name : peephole::OptionsFor(op))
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
            if (v.isObject() || v.isArray())
            {
                RespondPeepholeError(HttpStatusCode::k400BadRequest, "Bad Request",
                                       "'" + name + "' must be a number, a string or true / false", callback);
                return;
            }
            options[name] = v.isBool() ? (v.asBool() ? "true" : "false") : v.asString();
        }
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
    {
        RespondPeepholeError(HttpStatusCode::k404NotFound, "Not Found", "Emulator not found with ID: " + id, callback);
        return;
    }
    if (emulator->IsDestroying())
    {
        RespondPeepholeError(HttpStatusCode::k503ServiceUnavailable, "Service Unavailable", "Emulator is shutting down",
                               callback);
        return;
    }
    const peephole::Reply reply = peephole::Execute(*emulator, op, options);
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
