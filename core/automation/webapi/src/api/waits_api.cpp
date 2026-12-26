/// @file waits_api.cpp
/// @brief WebAPI routes of the wait accounting (docs/emulator/analysis/waits.md):
///   POST /waits/start   {max_gap?, sources? (an array or "ft812,tsconf"), ports? (an array or "0x27AF,0x00FE/0x00FF")}
///   POST /waits/stop
///   POST /waits/clear
///   GET  /waits/status
///   GET  /waits/report?top=
///
/// Every route is one waits::Execute operation (core/src/debugger/waits/waitscontrol.h): the checks, the answer and
/// its "text" are shared with the CLI, MCP, Lua and Python. A WebSocket `call` of a route runs the same handler.

#include <drogon/HttpResponse.h>
#include <emulator/emulator.h>
#include <json/json.h>

#include <algorithm>
#include <string>

#include "../common/statenode_json.h"
#include "../emulator_api.h"
#include "debugger/waits/waitscontrol.h"

using namespace drogon;
using namespace api::v1;

namespace api
{
namespace v1
{

extern void addCorsHeaders(HttpResponsePtr& resp);

namespace
{
void RespondWaitsError(HttpStatusCode status, const std::string& phrase, const std::string& message,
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

void EmulatorAPI::waitsOp(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                          const std::string& id, const std::string& op) const
{
    const auto& ops = waits::Operations();
    if (std::find(ops.begin(), ops.end(), op) == ops.end())
    {
        RespondWaitsError(HttpStatusCode::k404NotFound, "Not Found",
                          "no waits route '" + op + "' (start, stop, clear, status, report)", callback);
        return;
    }
    const bool write = op == "start" || op == "stop" || op == "clear";
    if (write && req->method() != drogon::Post)
    {
        RespondWaitsError(HttpStatusCode::k405MethodNotAllowed, "Method Not Allowed", "waits/" + op + " is a POST", callback);
        return;
    }
    // the options: the query's parameters the operation takes, then the JSON body's members
    waits::Options options;
    for (const std::string& name : waits::OptionsFor(op))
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
            if ((name == "sources" || name == "ports") && v.isArray())
            {
                std::string list;
                for (const Json::Value& e : v)
                    list += (list.empty() ? "" : ",") + e.asString();
                options[name] = list;
            }
            else if (v.isObject() || v.isArray())
            {
                RespondWaitsError(HttpStatusCode::k400BadRequest, "Bad Request",
                                  "'" + name + "' must be a number, a string or true / false", callback);
                return;
            }
            else
                options[name] = v.isBool() ? (v.asBool() ? "true" : "false") : v.asString();
        }
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
    {
        RespondWaitsError(HttpStatusCode::k404NotFound, "Not Found", "Emulator not found with ID: " + id, callback);
        return;
    }
    if (emulator->IsDestroying())
    {
        RespondWaitsError(HttpStatusCode::k503ServiceUnavailable, "Service Unavailable", "Emulator is shutting down",
                          callback);
        return;
    }
    const waits::Reply reply = waits::Execute(*emulator, op, options);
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
