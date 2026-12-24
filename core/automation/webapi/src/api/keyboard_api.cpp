// WebAPI Keyboard Injection Implementation
// 2026-01-27

#include "../emulator_api.h"

#include <drogon/HttpResponse.h>
#include <emulator/emulator.h>
#include <emulator/emulatormanager.h>
#include <debugger/debugmanager.h>
#include <debugger/keyboard/debugkeyboardmanager.h>
#include "../common/commandtyperjson.h"
#include <json/json.h>

using namespace drogon;
using namespace api::v1;

namespace api
{
namespace v1
{

// Helper function declared in emulator_api.cpp
extern void addCorsHeaders(HttpResponsePtr& resp);

/// The keys of a `key` text or of one `keys` item into `keys`: one name, or a chord of names held together joined
/// with '+' ("w+o"; DebugKeyboardManager::SplitKeyChord). 400 for a name DebugKeyboardManager cannot resolve (it
/// would silently ignore it, while the OpenAPI contract promises 400) and for a text with no name in it; the
/// message says how keys are written. Returns true when a response was sent.
static bool rejectUnknownKey(const std::string& keyName, std::vector<std::string>& keys,
                             const std::function<void(const HttpResponsePtr&)>& callback)
{
    std::string refusal;
    if (DebugKeyboardManager::ParseKeyChord(keyName, keys, refusal))
        return false;

    Json::Value error;
    error["error"] = "Bad Request";
    error["message"] = refusal + ". Use GET /api/v1/emulator/{id}/keyboard/keys for valid names";

    auto resp = HttpResponse::newHttpJsonResponse(error);
    resp->setStatusCode(HttpStatusCode::k400BadRequest);
    addCorsHeaders(resp);
    callback(resp);
    return true;
}

namespace
{
    /// count (1..MAX_TAP_COUNT, default 1) and gap_frames (default 0) of a tap / combo body; false after a 400
    bool ParseTapRepeat(const Json::Value& json, uint16_t& count, uint16_t& gapFrames,
                        std::function<void(const HttpResponsePtr&)>& callback)
    {
        count = 1;
        gapFrames = 0;
        auto fail = [&](const std::string& message) {
            Json::Value error;
            error["error"] = "Bad Request";
            error["message"] = message;
            auto resp = HttpResponse::newHttpJsonResponse(error);
            resp->setStatusCode(HttpStatusCode::k400BadRequest);
            addCorsHeaders(resp);
            callback(resp);
            return false;
        };
        if (json.isMember("count"))
        {
            if (!json["count"].isUInt() || json["count"].asUInt() < 1 || json["count"].asUInt() > DebugKeyboardManager::MAX_TAP_COUNT)
                return fail("count must be 1.." + std::to_string(DebugKeyboardManager::MAX_TAP_COUNT));
            count = static_cast<uint16_t>(json["count"].asUInt());
        }
        if (json.isMember("gap_frames"))
        {
            if (!json["gap_frames"].isUInt() || json["gap_frames"].asUInt() > 500)
                return fail("gap_frames must be 0..500");
            gapFrames = static_cast<uint16_t>(json["gap_frames"].asUInt());
        }
        return true;
    }
}

/// @brief POST /api/v1/emulator/{id}/keyboard/tap
/// @brief Tap a key (press and release)
void EmulatorAPI::keyTap(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                         const std::string& id) const
{
    auto manager = EmulatorManager::GetInstance();
    auto emulator = manager->GetEmulator(id);

    if (!emulator)
    {
        Json::Value error;
        error["error"] = "Not Found";
        error["message"] = "Emulator with specified ID not found";

        auto resp = HttpResponse::newHttpJsonResponse(error);
        resp->setStatusCode(HttpStatusCode::k404NotFound);
        addCorsHeaders(resp);
        callback(resp);
        return;
    }

    EmulatorContext* context = emulator->GetContext();
    if (!context || !context->pDebugManager->GetKeyboardManager())
    {
        Json::Value error;
        error["error"] = "Internal Error";
        error["message"] = "Keyboard manager not available";

        auto resp = HttpResponse::newHttpJsonResponse(error);
        resp->setStatusCode(HttpStatusCode::k500InternalServerError);
        addCorsHeaders(resp);
        callback(resp);
        return;
    }

    auto json = req->getJsonObject();
    if (!json || !json->isMember("key"))
    {
        Json::Value error;
        error["error"] = "Bad Request";
        error["message"] = "Missing 'key' field in request body";

        auto resp = HttpResponse::newHttpJsonResponse(error);
        resp->setStatusCode(HttpStatusCode::k400BadRequest);
        addCorsHeaders(resp);
        callback(resp);
        return;
    }

    std::string keyName = (*json)["key"].asString();
    std::vector<std::string> chord;
    if (rejectUnknownKey(keyName, chord, callback))
        return;
    uint16_t frames = json->isMember("frames") ? (*json)["frames"].asUInt() : 2;
    uint16_t count = 1, gapFrames = 0;
    if (!ParseTapRepeat(*json, count, gapFrames, callback))
        return;

    // "w+o": the keys of a chord go down and up together, like /keyboard/combo
    if (chord.size() == 1)
        context->pDebugManager->GetKeyboardManager()->TapKeyRepeated(chord.front(), frames, count, gapFrames);
    else
        context->pDebugManager->GetKeyboardManager()->TapComboRepeated(chord, frames, count, gapFrames);

    Json::Value ret;
    ret["success"] = true;
    ret["key"] = keyName;
    ret["frames"] = frames;
    ret["count"] = count;
    ret["gap_frames"] = gapFrames;
    ret["message"] = "Key tapped: " + keyName;

    auto resp = HttpResponse::newHttpJsonResponse(ret);
    addCorsHeaders(resp);
    callback(resp);
}

/// @brief POST /api/v1/emulator/{id}/keyboard/press
/// @brief Press and hold a key
void EmulatorAPI::keyPress(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                           const std::string& id) const
{
    auto manager = EmulatorManager::GetInstance();
    auto emulator = manager->GetEmulator(id);

    if (!emulator)
    {
        Json::Value error;
        error["error"] = "Not Found";
        error["message"] = "Emulator with specified ID not found";

        auto resp = HttpResponse::newHttpJsonResponse(error);
        resp->setStatusCode(HttpStatusCode::k404NotFound);
        addCorsHeaders(resp);
        callback(resp);
        return;
    }

    EmulatorContext* context = emulator->GetContext();
    if (!context || !context->pDebugManager->GetKeyboardManager())
    {
        Json::Value error;
        error["error"] = "Internal Error";
        error["message"] = "Keyboard manager not available";

        auto resp = HttpResponse::newHttpJsonResponse(error);
        resp->setStatusCode(HttpStatusCode::k500InternalServerError);
        addCorsHeaders(resp);
        callback(resp);
        return;
    }

    auto json = req->getJsonObject();
    if (!json || !json->isMember("key"))
    {
        Json::Value error;
        error["error"] = "Bad Request";
        error["message"] = "Missing 'key' field in request body";

        auto resp = HttpResponse::newHttpJsonResponse(error);
        resp->setStatusCode(HttpStatusCode::k400BadRequest);
        addCorsHeaders(resp);
        callback(resp);
        return;
    }

    std::string keyName = (*json)["key"].asString();
    std::vector<std::string> chord;
    if (rejectUnknownKey(keyName, chord, callback))
        return;
    if (chord.size() == 1)
        context->pDebugManager->GetKeyboardManager()->PressKey(chord.front());
    else
        context->pDebugManager->GetKeyboardManager()->PressCombo(chord);  // "w+o": held together

    Json::Value ret;
    ret["success"] = true;
    ret["key"] = keyName;
    ret["message"] = "Key pressed: " + keyName;

    auto resp = HttpResponse::newHttpJsonResponse(ret);
    addCorsHeaders(resp);
    callback(resp);
}

/// @brief POST /api/v1/emulator/{id}/keyboard/release
/// @brief Release a held key
void EmulatorAPI::keyRelease(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                             const std::string& id) const
{
    auto manager = EmulatorManager::GetInstance();
    auto emulator = manager->GetEmulator(id);

    if (!emulator)
    {
        Json::Value error;
        error["error"] = "Not Found";
        error["message"] = "Emulator with specified ID not found";

        auto resp = HttpResponse::newHttpJsonResponse(error);
        resp->setStatusCode(HttpStatusCode::k404NotFound);
        addCorsHeaders(resp);
        callback(resp);
        return;
    }

    EmulatorContext* context = emulator->GetContext();
    if (!context || !context->pDebugManager->GetKeyboardManager())
    {
        Json::Value error;
        error["error"] = "Internal Error";
        error["message"] = "Keyboard manager not available";

        auto resp = HttpResponse::newHttpJsonResponse(error);
        resp->setStatusCode(HttpStatusCode::k500InternalServerError);
        addCorsHeaders(resp);
        callback(resp);
        return;
    }

    auto json = req->getJsonObject();
    if (!json || !json->isMember("key"))
    {
        Json::Value error;
        error["error"] = "Bad Request";
        error["message"] = "Missing 'key' field in request body";

        auto resp = HttpResponse::newHttpJsonResponse(error);
        resp->setStatusCode(HttpStatusCode::k400BadRequest);
        addCorsHeaders(resp);
        callback(resp);
        return;
    }

    std::string keyName = (*json)["key"].asString();
    std::vector<std::string> chord;
    if (rejectUnknownKey(keyName, chord, callback))
        return;
    if (chord.size() == 1)
        context->pDebugManager->GetKeyboardManager()->ReleaseKey(chord.front());
    else
        context->pDebugManager->GetKeyboardManager()->ReleaseCombo(chord);  // "w+o": released together

    Json::Value ret;
    ret["success"] = true;
    ret["key"] = keyName;
    ret["message"] = "Key released: " + keyName;

    auto resp = HttpResponse::newHttpJsonResponse(ret);
    addCorsHeaders(resp);
    callback(resp);
}

/// @brief POST /api/v1/emulator/{id}/keyboard/set
/// @brief The complete held-key state in one call: {"keys": ["w", "o"]} (or one text, "w+o") holds exactly these
/// keys and releases every other injected key; {"keys": []} releases all (DebugKeyboardManager::SetHeldKeys)
void EmulatorAPI::keySet(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                         const std::string& id) const
{
    const auto reply = [&callback](HttpStatusCode status, const Json::Value& body) {
        auto resp = HttpResponse::newHttpJsonResponse(body);
        resp->setStatusCode(status);
        addCorsHeaders(resp);
        callback(resp);
    };
    const auto fail = [&reply](HttpStatusCode status, const char* error, const std::string& message) {
        Json::Value body;
        body["error"] = error;
        body["message"] = message;
        reply(status, body);
    };

    auto emulator = EmulatorManager::GetInstance()->GetEmulator(id);
    if (!emulator)
        return fail(HttpStatusCode::k404NotFound, "Not Found", "Emulator with specified ID not found");

    EmulatorContext* context = emulator->GetContext();
    if (!context || !context->pDebugManager->GetKeyboardManager())
        return fail(HttpStatusCode::k500InternalServerError, "Internal Error", "Keyboard manager not available");

    // "keys": a list of names (items may be chords) or one text with the names joined by '+'
    auto json = req->getJsonObject();
    std::vector<std::string> names;
    bool given = false;
    if (json && json->isMember("keys"))
    {
        const Json::Value& keys = (*json)["keys"];
        if (keys.isString())
        {
            // "" and "none" are the empty state; a text is one chord
            given = true;
            if (!keys.asString().empty() && keys.asString() != "none")
                names.push_back(keys.asString());
        }
        else if (keys.isArray())
        {
            given = true;
            for (const Json::Value& key : keys)
            {
                if (!key.isString())
                    given = false;
                else
                    names.push_back(key.asString());
            }
        }
    }
    if (!given)
        return fail(HttpStatusCode::k400BadRequest, "Bad Request",
                    "Missing 'keys' in request body: a list of key names ([\"w\", \"o\"]; [] releases all) or one "
                    "text with the names joined by '+' (\"w+o\")");

    std::string refusal;
    std::vector<std::string> held;
    switch (context->pDebugManager->GetKeyboardManager()->SetHeldKeys(names, refusal, &held))
    {
        case DebugKeyboardManager::SetHeldKeysStatus::Ok:
            break;
        case DebugKeyboardManager::SetHeldKeysStatus::UnknownKey:
            return fail(HttpStatusCode::k400BadRequest, "Bad Request",
                        refusal + ". Nothing changed. Use GET /api/v1/emulator/{id}/keyboard/keys for valid names");
        case DebugKeyboardManager::SetHeldKeysStatus::InputOwned:
        default:
            return fail(HttpStatusCode::k409Conflict, "Conflict", refusal);
    }

    Json::Value ret;
    ret["success"] = true;
    ret["keys"] = Json::Value(Json::arrayValue);
    std::string list;
    for (const std::string& name : held)
    {
        ret["keys"].append(name);
        list += (list.empty() ? "" : ", ") + name;
    }
    ret["count"] = static_cast<Json::UInt>(held.size());
    ret["message"] = held.empty() ? std::string("All injected keys released")
                                  : "Keys held: " + list + " (every other injected key released)";
    reply(HttpStatusCode::k200OK, ret);
}

/// @brief POST /api/v1/emulator/{id}/keyboard/combo
/// @brief Tap multiple keys simultaneously
void EmulatorAPI::keyCombo(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                           const std::string& id) const
{
    auto manager = EmulatorManager::GetInstance();
    auto emulator = manager->GetEmulator(id);

    if (!emulator)
    {
        Json::Value error;
        error["error"] = "Not Found";
        error["message"] = "Emulator with specified ID not found";

        auto resp = HttpResponse::newHttpJsonResponse(error);
        resp->setStatusCode(HttpStatusCode::k404NotFound);
        addCorsHeaders(resp);
        callback(resp);
        return;
    }

    EmulatorContext* context = emulator->GetContext();
    if (!context || !context->pDebugManager->GetKeyboardManager())
    {
        Json::Value error;
        error["error"] = "Internal Error";
        error["message"] = "Keyboard manager not available";

        auto resp = HttpResponse::newHttpJsonResponse(error);
        resp->setStatusCode(HttpStatusCode::k500InternalServerError);
        addCorsHeaders(resp);
        callback(resp);
        return;
    }

    auto json = req->getJsonObject();
    if (!json || !json->isMember("keys") || !(*json)["keys"].isArray())
    {
        Json::Value error;
        error["error"] = "Bad Request";
        error["message"] = "Missing or invalid 'keys' array in request body";

        auto resp = HttpResponse::newHttpJsonResponse(error);
        resp->setStatusCode(HttpStatusCode::k400BadRequest);
        addCorsHeaders(resp);
        callback(resp);
        return;
    }

    std::vector<std::string> keyNames;
    for (const auto& key : (*json)["keys"])
    {
        if (rejectUnknownKey(key.asString(), keyNames, callback))  // an item may be a chord itself ("w+o")
            return;
    }

    uint16_t frames = json->isMember("frames") ? (*json)["frames"].asUInt() : 2;
    uint16_t count = 1, gapFrames = 0;
    if (!ParseTapRepeat(*json, count, gapFrames, callback))
        return;
    context->pDebugManager->GetKeyboardManager()->TapComboRepeated(keyNames, frames, count, gapFrames);

    Json::Value ret;
    ret["success"] = true;
    ret["keys"] = (*json)["keys"];
    ret["count"] = count;
    ret["gap_frames"] = gapFrames;
    ret["frames"] = frames;
    ret["message"] = "Key combo tapped";

    auto resp = HttpResponse::newHttpJsonResponse(ret);
    addCorsHeaders(resp);
    callback(resp);
}

/// @brief POST /api/v1/emulator/{id}/keyboard/schedule
/// @brief Timed keys the frames that run next play: {"keys": "10:p*20, 40:o*30"} or ["10:p*20", "40:o*30"]
void EmulatorAPI::keySchedule(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                              const std::string& id) const
{
    auto reply = [&callback](HttpStatusCode code, const Json::Value& body) {
        auto resp = HttpResponse::newHttpJsonResponse(body);
        resp->setStatusCode(code);
        addCorsHeaders(resp);
        callback(resp);
    };
    auto fail = [&reply](HttpStatusCode code, const std::string& kind, const std::string& message) {
        Json::Value error;
        error["error"] = kind;
        error["message"] = message;
        reply(code, error);
    };

    auto emulator = EmulatorManager::GetInstance()->GetEmulator(id);
    if (!emulator)
    {
        fail(HttpStatusCode::k404NotFound, "Not Found", "Emulator with specified ID not found");
        return;
    }
    EmulatorContext* context = emulator->GetContext();
    DebugKeyboardManager* keys =
        context && context->pDebugManager ? context->pDebugManager->GetKeyboardManager() : nullptr;
    if (!keys)
    {
        fail(HttpStatusCode::k500InternalServerError, "Internal Error", "Keyboard manager not available");
        return;
    }

    auto json = req->getJsonObject();
    std::vector<std::string> items;
    if (json && json->isMember("keys") && (*json)["keys"].isString())
        items.push_back((*json)["keys"].asString());
    else if (json && json->isMember("keys") && (*json)["keys"].isArray())
    {
        for (const Json::Value& item : (*json)["keys"])
            items.push_back(item.asString());
    }
    else
    {
        fail(HttpStatusCode::k400BadRequest, "Bad Request",
             "'keys' is required: \"10:p*20, 40:o*30\" (p pressed after 10 frames, held 20) or an array of such items");
        return;
    }

    const std::string error = keys->QueueSchedule(items);
    if (!error.empty())
    {
        fail(HttpStatusCode::k400BadRequest, "Bad Request", error + "; nothing was queued");
        return;
    }

    Json::Value ret;
    ret["success"] = true;
    ret["keys"] = (*json)["keys"];
    ret["message"] = "Key schedule queued: the frames that run next play it (run_frames, run_until, resume)";
    reply(HttpStatusCode::k200OK, ret);
}

/// @brief POST /api/v1/emulator/{id}/keyboard/macro
/// @brief Execute a predefined macro
void EmulatorAPI::keyMacro(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                           const std::string& id) const
{
    auto manager = EmulatorManager::GetInstance();
    auto emulator = manager->GetEmulator(id);

    if (!emulator)
    {
        Json::Value error;
        error["error"] = "Not Found";
        error["message"] = "Emulator with specified ID not found";

        auto resp = HttpResponse::newHttpJsonResponse(error);
        resp->setStatusCode(HttpStatusCode::k404NotFound);
        addCorsHeaders(resp);
        callback(resp);
        return;
    }

    EmulatorContext* context = emulator->GetContext();
    if (!context || !context->pDebugManager->GetKeyboardManager())
    {
        Json::Value error;
        error["error"] = "Internal Error";
        error["message"] = "Keyboard manager not available";

        auto resp = HttpResponse::newHttpJsonResponse(error);
        resp->setStatusCode(HttpStatusCode::k500InternalServerError);
        addCorsHeaders(resp);
        callback(resp);
        return;
    }

    auto json = req->getJsonObject();
    if (!json || !json->isMember("name"))
    {
        Json::Value error;
        error["error"] = "Bad Request";
        error["message"] = "Missing 'name' field in request body";

        auto resp = HttpResponse::newHttpJsonResponse(error);
        resp->setStatusCode(HttpStatusCode::k400BadRequest);
        addCorsHeaders(resp);
        callback(resp);
        return;
    }

    std::string macroName = (*json)["name"].asString();
    bool success = context->pDebugManager->GetKeyboardManager()->ExecuteNamedSequence(macroName);

    Json::Value ret;
    ret["success"] = success;
    ret["macro"] = macroName;
    ret["message"] = success ? ("Macro executed: " + macroName) : ("Unknown macro: " + macroName);

    auto resp = HttpResponse::newHttpJsonResponse(ret);
    if (!success)
    {
        resp->setStatusCode(HttpStatusCode::k400BadRequest);
    }
    addCorsHeaders(resp);
    callback(resp);
}

/// @brief POST /api/v1/emulator/{id}/keyboard/type
/// @brief Type text with auto modifier handling
void EmulatorAPI::keyType(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                          const std::string& id) const
{
    auto manager = EmulatorManager::GetInstance();
    auto emulator = manager->GetEmulator(id);

    if (!emulator)
    {
        Json::Value error;
        error["error"] = "Not Found";
        error["message"] = "Emulator with specified ID not found";

        auto resp = HttpResponse::newHttpJsonResponse(error);
        resp->setStatusCode(HttpStatusCode::k404NotFound);
        addCorsHeaders(resp);
        callback(resp);
        return;
    }

    EmulatorContext* context = emulator->GetContext();
    if (!context || !context->pDebugManager->GetKeyboardManager())
    {
        Json::Value error;
        error["error"] = "Internal Error";
        error["message"] = "Keyboard manager not available";

        auto resp = HttpResponse::newHttpJsonResponse(error);
        resp->setStatusCode(HttpStatusCode::k500InternalServerError);
        addCorsHeaders(resp);
        callback(resp);
        return;
    }

    auto json = req->getJsonObject();
    if (!json || !json->isMember("text"))
    {
        Json::Value error;
        error["error"] = "Bad Request";
        error["message"] = "Missing 'text' field in request body";

        auto resp = HttpResponse::newHttpJsonResponse(error);
        resp->setStatusCode(HttpStatusCode::k400BadRequest);
        addCorsHeaders(resp);
        callback(resp);
        return;
    }

    std::string text = (*json)["text"].asString();
    uint16_t delayFrames = json->isMember("delay_frames") ? (*json)["delay_frames"].asUInt() : 2;
    bool tokenized = json->isMember("tokenized") ? (*json)["tokenized"].asBool() : false;

    if (tokenized)
    {
        // A BASIC line typed into the editor the way the editor needs it
        // (keywords as keys in the 48K editor, letters in the 128K editor),
        // each key proven taken and inserted; ENTER is not pressed
        // (basic/run does that). delay_frames does not apply: the ROM paces it
        CommandTyper::Options options;
        options.pressEnter = false;
        const CommandTyper::Result result = CommandTyper::TypeAndWait(*emulator, text, options);

        Json::Value ret = CommandTyperResultToJson(result, json->isMember("trace") && (*json)["trace"].asBool());
        ret["text"] = text;
        ret["tokenized"] = true;

        auto resp = HttpResponse::newHttpJsonResponse(ret);
        resp->setStatusCode(CommandTyperHttpStatus(result));
        addCorsHeaders(resp);
        callback(resp);
        return;
    }

    const std::string untypeable = context->pDebugManager->GetKeyboardManager()->TypeText(text, delayFrames);
    if (!untypeable.empty())
    {
        // Nothing was queued: name each character so the caller can fix the text
        std::string list;
        Json::Value chars(Json::arrayValue);
        for (const char c : untypeable)
        {
            static const char* hex = "0123456789ABCDEF";
            const auto code = static_cast<unsigned char>(c);
            std::string item = "#";
            item += hex[code >> 4];
            item += hex[code & 0x0F];
            chars.append(item);
            list += (list.empty() ? "" : ", ") + item;
        }

        Json::Value error;
        error["error"] = "Bad Request";
        error["message"] = "no key types these characters, nothing was typed: " + list;
        error["untypeable"] = chars;

        auto resp = HttpResponse::newHttpJsonResponse(error);
        resp->setStatusCode(HttpStatusCode::k400BadRequest);
        addCorsHeaders(resp);
        callback(resp);
        return;
    }

    Json::Value ret;
    ret["success"] = true;
    ret["text"] = text;
    ret["length"] = static_cast<Json::UInt>(text.length());
    ret["delay_frames"] = delayFrames;
    ret["tokenized"] = tokenized;
    ret["message"] = "Text queued for typing";

    auto resp = HttpResponse::newHttpJsonResponse(ret);
    addCorsHeaders(resp);
    callback(resp);
}

/// @brief POST /api/v1/emulator/{id}/keyboard/release_all
/// @brief Release all pressed keys
void EmulatorAPI::keyReleaseAll(const HttpRequestPtr& /*req*/, std::function<void(const HttpResponsePtr&)>&& callback,
                                const std::string& id) const
{
    auto manager = EmulatorManager::GetInstance();
    auto emulator = manager->GetEmulator(id);

    if (!emulator)
    {
        Json::Value error;
        error["error"] = "Not Found";
        error["message"] = "Emulator with specified ID not found";

        auto resp = HttpResponse::newHttpJsonResponse(error);
        resp->setStatusCode(HttpStatusCode::k404NotFound);
        addCorsHeaders(resp);
        callback(resp);
        return;
    }

    EmulatorContext* context = emulator->GetContext();
    if (!context || !context->pDebugManager->GetKeyboardManager())
    {
        Json::Value error;
        error["error"] = "Internal Error";
        error["message"] = "Keyboard manager not available";

        auto resp = HttpResponse::newHttpJsonResponse(error);
        resp->setStatusCode(HttpStatusCode::k500InternalServerError);
        addCorsHeaders(resp);
        callback(resp);
        return;
    }

    const bool dropped = context->pDebugManager->GetKeyboardManager()->ReleaseAllKeys();

    Json::Value ret;
    ret["success"] = true;
    ret["sequence_dropped"] = dropped;
    ret["message"] = dropped ? "All keys released; the queued key schedule was dropped too" : "All keys released";

    auto resp = HttpResponse::newHttpJsonResponse(ret);
    addCorsHeaders(resp);
    callback(resp);
}

/// @brief POST /api/v1/emulator/{id}/keyboard/abort
/// @brief Abort current key sequence
void EmulatorAPI::keyAbort(const HttpRequestPtr& /*req*/, std::function<void(const HttpResponsePtr&)>&& callback,
                           const std::string& id) const
{
    auto manager = EmulatorManager::GetInstance();
    auto emulator = manager->GetEmulator(id);

    if (!emulator)
    {
        Json::Value error;
        error["error"] = "Not Found";
        error["message"] = "Emulator with specified ID not found";

        auto resp = HttpResponse::newHttpJsonResponse(error);
        resp->setStatusCode(HttpStatusCode::k404NotFound);
        addCorsHeaders(resp);
        callback(resp);
        return;
    }

    EmulatorContext* context = emulator->GetContext();
    if (!context || !context->pDebugManager->GetKeyboardManager())
    {
        Json::Value error;
        error["error"] = "Internal Error";
        error["message"] = "Keyboard manager not available";

        auto resp = HttpResponse::newHttpJsonResponse(error);
        resp->setStatusCode(HttpStatusCode::k500InternalServerError);
        addCorsHeaders(resp);
        callback(resp);
        return;
    }

    context->pDebugManager->GetKeyboardManager()->AbortSequence();

    Json::Value ret;
    ret["success"] = true;
    ret["message"] = "Key sequence aborted";

    auto resp = HttpResponse::newHttpJsonResponse(ret);
    addCorsHeaders(resp);
    callback(resp);
}

/// @brief GET /api/v1/emulator/{id}/keyboard/status
/// @brief Get keyboard injection status
void EmulatorAPI::keyStatus(const HttpRequestPtr& /*req*/, std::function<void(const HttpResponsePtr&)>&& callback,
                            const std::string& id) const
{
    auto manager = EmulatorManager::GetInstance();
    auto emulator = manager->GetEmulator(id);

    if (!emulator)
    {
        Json::Value error;
        error["error"] = "Not Found";
        error["message"] = "Emulator with specified ID not found";

        auto resp = HttpResponse::newHttpJsonResponse(error);
        resp->setStatusCode(HttpStatusCode::k404NotFound);
        addCorsHeaders(resp);
        callback(resp);
        return;
    }

    EmulatorContext* context = emulator->GetContext();
    if (!context || !context->pDebugManager->GetKeyboardManager())
    {
        Json::Value error;
        error["error"] = "Internal Error";
        error["message"] = "Keyboard manager not available";

        auto resp = HttpResponse::newHttpJsonResponse(error);
        resp->setStatusCode(HttpStatusCode::k500InternalServerError);
        addCorsHeaders(resp);
        callback(resp);
        return;
    }

    Json::Value ret;
    ret["emulator_id"] = id;
    ret["sequence_running"] = context->pDebugManager->GetKeyboardManager()->IsSequenceRunning();
    ret["available"] = true;
    if (Keyboard* keyboard = context->pKeyboard)
    {
        // Where the host keyboard goes: the ZX matrix, the PS/2 controller, both
        ret["host_route"] = Keyboard::HostRouteName(keyboard->GetHostRoute());
        ret["host_route_effective"] = Keyboard::HostRouteName(keyboard->EffectiveHostRoute());
        ret["ps2_controller"] = keyboard->HasPs2Sink();
        // Which controller, when it has a name (Profi: "PROFI-XT firmware 1.27" / "PROFI-XT table")
        ret["keyboard_controller"] = keyboard->HasPs2Sink() ? keyboard->GetPs2Sink()->ControllerName() : std::string();
    }

    auto resp = HttpResponse::newHttpJsonResponse(ret);
    addCorsHeaders(resp);
    callback(resp);
}

/// @brief GET /api/v1/emulator/{id}/keyboard/keys
/// @brief List all recognized key names
void EmulatorAPI::keyList(const HttpRequestPtr& /*req*/, std::function<void(const HttpResponsePtr&)>&& callback,
                          const std::string& id) const
{
    auto manager = EmulatorManager::GetInstance();
    auto emulator = manager->GetEmulator(id);

    if (!emulator)
    {
        Json::Value error;
        error["error"] = "Not Found";
        error["message"] = "Emulator with specified ID not found";

        auto resp = HttpResponse::newHttpJsonResponse(error);
        resp->setStatusCode(HttpStatusCode::k404NotFound);
        addCorsHeaders(resp);
        callback(resp);
        return;
    }

    Json::Value ret;
    ret["emulator_id"] = id;

    Json::Value keys(Json::arrayValue);
    auto keyNames = DebugKeyboardManager::GetAllKeyNames();
    for (const auto& name : keyNames)
    {
        keys.append(name);
    }
    ret["keys"] = keys;
    ret["count"] = static_cast<Json::UInt>(keyNames.size());

    auto resp = HttpResponse::newHttpJsonResponse(ret);
    addCorsHeaders(resp);
    callback(resp);
}

} // namespace v1
} // namespace api

/// @brief POST /api/v1/emulator/{id}/keyboard/route {"route": "auto|matrix|ps2|both"}
/// @brief Where the host keyboard goes: the ZX matrix, the PS/2 controller (ZX-Evo AVR, ATM Turbo 2+), both
void EmulatorAPI::keyRoute(const HttpRequestPtr& req, std::function<void(const HttpResponsePtr&)>&& callback,
                           const std::string& id) const
{
    auto emulator = EmulatorManager::GetInstance()->GetEmulator(id);
    auto reply = [&](HttpStatusCode code, const Json::Value& body) {
        auto resp = HttpResponse::newHttpJsonResponse(body);
        resp->setStatusCode(code);
        addCorsHeaders(resp);
        callback(resp);
    };
    if (!emulator || !emulator->GetContext() || !emulator->GetContext()->pKeyboard)
    {
        Json::Value error;
        error["error"] = "Not Found";
        error["message"] = "Emulator with specified ID not found";
        reply(HttpStatusCode::k404NotFound, error);
        return;
    }
    auto json = req->getJsonObject();
    const std::string route = (json && json->isMember("route")) ? (*json)["route"].asString() : std::string();
    Keyboard* keyboard = emulator->GetContext()->pKeyboard;
    std::string error;
    if (!keyboard->RequestHostRoute(route, error))
    {
        Json::Value body;
        body["error"] = error.find("TTD") != std::string::npos ? "Conflict" : "Bad Request";
        body["message"] = error;
        reply(error.find("TTD") != std::string::npos ? HttpStatusCode::k409Conflict : HttpStatusCode::k400BadRequest, body);
        return;
    }
    Json::Value ret;
    ret["host_route"] = Keyboard::HostRouteName(keyboard->GetHostRoute());
    ret["host_route_effective"] = Keyboard::HostRouteName(keyboard->EffectiveHostRoute());
    ret["ps2_controller"] = keyboard->HasPs2Sink();
    ret["keyboard_controller"] = keyboard->HasPs2Sink() ? keyboard->GetPs2Sink()->ControllerName() : std::string();
    reply(HttpStatusCode::k200OK, ret);
}
