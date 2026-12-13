/// @file irq_api.cpp
/// @brief WebAPI routes of the frame INT diagnostics (docs/emulator/analysis/interrupts.md):
///   POST /irq/start   {config? (the configuration object or its JSON text) | file?, events?, max_events?, late_t?}
///   POST /irq/stop
///   POST /irq/reset
///   GET  /irq/status
///   GET  /irq/report?top=
///
/// Every route is one irq::Execute operation (core/src/debugger/interrupts/irqcontrol.h): the checks, the answer and
/// its "text" are shared with the CLI, MCP, Lua and Python. A WebSocket `call` of a route runs the same handler.

#include <drogon/HttpResponse.h>
#include <emulator/emulator.h>
#include <json/json.h>

#include <algorithm>
#include <string>

#include "../common/statenode_json.h"
#include "../emulator_api.h"
#include "debugger/interrupts/irqcontrol.h"

using namespace drogon;
using namespace api::v1;

namespace api
{
namespace v1
{

extern void addCorsHeaders(HttpResponsePtr& resp);

namespace
{
void RespondIrqError(HttpStatusCode status, const std::string& phrase, const std::string& message,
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

std::string CompactJson(const Json::Value& value)
{
    Json::StreamWriterBuilder builder;
    builder["indentation"] = "";
    return Json::writeString(builder, value);
}
}  // namespace

void EmulatorAPI::irqOp(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                        const std::string& id, const std::string& op) const
{
    const auto& ops = irq::Operations();
    if (std::find(ops.begin(), ops.end(), op) == ops.end())
    {
        RespondIrqError(HttpStatusCode::k404NotFound, "Not Found",
                        "no irq route '" + op + "' (start, stop, reset, status, report)", callback);
        return;
    }
    const bool write = op == "start" || op == "stop" || op == "reset";
    if (write && req->method() != drogon::Post)
    {
        RespondIrqError(HttpStatusCode::k405MethodNotAllowed, "Method Not Allowed", "irq/" + op + " is a POST", callback);
        return;
    }
    // the options: the query's parameters the operation takes, then the JSON body's members
    irq::Options options;
    for (const std::string& name : irq::OptionsFor(op))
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
            if (name == "config" && v.isObject())
                options[name] = CompactJson(v);  // the configuration itself
            else if (name == "events" && v.isArray())
            {
                std::string list;
                for (const Json::Value& e : v)
                    list += (list.empty() ? "" : ",") + e.asString();
                options[name] = list;
            }
            else if (v.isObject() || v.isArray())
            {
                RespondIrqError(HttpStatusCode::k400BadRequest, "Bad Request",
                                "'" + name + "' must be a number, a string or true / false", callback);
                return;
            }
            else
                options[name] = v.isBool() ? (v.asBool() ? "true" : "false") : v.asString();
        }
    auto emulator = getEmulatorByIdOrIndex(id);
    if (!emulator)
    {
        RespondIrqError(HttpStatusCode::k404NotFound, "Not Found", "Emulator not found with ID: " + id, callback);
        return;
    }
    if (emulator->IsDestroying())
    {
        RespondIrqError(HttpStatusCode::k503ServiceUnavailable, "Service Unavailable", "Emulator is shutting down",
                        callback);
        return;
    }
    const irq::Reply reply = irq::Execute(*emulator, op, options);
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
