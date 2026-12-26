/// @file displaylog_api.cpp
/// @brief WebAPI routes of the FT812 display log (docs/emulator/analysis/display-log.md):
///   POST /displaylog/start   {capacity?}
///   POST /displaylog/stop
///   POST /displaylog/clear
///   GET  /displaylog/status
///   GET  /displaylog/report?last=
///
/// Every route is one displaylog::Execute operation (core/src/emulator/platforms/tsconf/displaylogcontrol.h): the
/// checks, the answer and its "text" are shared with the CLI, MCP, Lua and Python. A WebSocket `call` of a route runs
/// the same handler.

#include <drogon/HttpResponse.h>
#include <emulator/emulator.h>
#include <json/json.h>

#include <algorithm>
#include <string>

#include "../common/statenode_json.h"
#include "../emulator_api.h"
#include "emulator/platforms/tsconf/displaylogcontrol.h"

using namespace drogon;
using namespace api::v1;

namespace api
{
namespace v1
{

extern void addCorsHeaders(HttpResponsePtr& resp);

namespace
{
void RespondDisplayLogError(HttpStatusCode status, const std::string& phrase, const std::string& message,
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

void EmulatorAPI::displaylogOp(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                          const std::string& id, const std::string& op) const
{
    const auto& ops = displaylog::Operations();
    if (std::find(ops.begin(), ops.end(), op) == ops.end())
    {
        RespondDisplayLogError(HttpStatusCode::k404NotFound, "Not Found",
                          "no displaylog route '" + op + "' (start, stop, clear, status, report)", callback);
        return;
    }
    const bool write = op == "start" || op == "stop" || op == "clear";
    if (write && req->method() != drogon::Post)
    {
        RespondDisplayLogError(HttpStatusCode::k405MethodNotAllowed, "Method Not Allowed", "displaylog/" + op + " is a POST", callback);
        return;
    }
    // the options: the query's parameters the operation takes, then the JSON body's members
    displaylog::Options options;
    for (const std::string& name : displaylog::OptionsFor(op))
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
                RespondDisplayLogError(HttpStatusCode::k400BadRequest, "Bad Request",
                                  "'" + name + "' must be a number, a string or true / false", callback);
                return;
            }
            else
                options[name] = v.isBool() ? (v.asBool() ? "true" : "false") : v.asString();
        }
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
    {
        RespondDisplayLogError(HttpStatusCode::k404NotFound, "Not Found", "Emulator not found with ID: " + id, callback);
        return;
    }
    if (emulator->IsDestroying())
    {
        RespondDisplayLogError(HttpStatusCode::k503ServiceUnavailable, "Service Unavailable", "Emulator is shutting down",
                          callback);
        return;
    }
    const displaylog::Reply reply = displaylog::Execute(*emulator, op, options);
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
