    // Frame INT diagnostics (irq::Execute, docs/emulator/analysis/interrupts.md): the always-on pulse counters and the
    // optional event capture (missed pulses, guards, late acceptances)
    {
        const auto idParameter = [](Json::Value& operation) {
            operation["parameters"][0]["name"] = "id";
            operation["parameters"][0]["in"] = "path";
            operation["parameters"][0]["required"] = true;
            operation["parameters"][0]["schema"]["type"] = "string";
        };
        const char* const prefix = "/api/v1/emulator/{id}/irq/";
        const auto route = [&](const char* op, const char* method) -> Json::Value& {
            return paths[std::string(prefix) + op][method];
        };
        const char* const statusFields =
            "tracking (ula, source, rzx), accepted_total, raised, accepted, retriggered, missed, missed_by_reason {di, "
            "di_halt, ei_shadow, iff1_set, nmi}, masked, latency {min, max, mean} | null, capture {active, source, "
            "events, max_events, late_t, counts {missed_di, missed_di_halt, missed_ei_shadow, missed_iff1_set, "
            "missed_nmi, guard_busy, late}, recorded, omitted, bucket_overflow, guards [{name, where, symbol?, type, "
            "idle, busy}]}, text";

        Json::Value& start = route("start", "post");
        start["summary"] = "Start the frame INT event capture (free until started)";
        start["tags"].append("Debug Commands");
        start["description"] =
            "Records the frame pulses that ended untaken (with the reason and the CPU state), acceptances while a guard "
            "held a non-idle value, and acceptances later than late_t. The configuration as `config` (an object "
            "{version: 1, events, max_events, late_t, guards: [{name, at | symbol, type: u8 | u16le, idle}]} or its "
            "JSON text) or a `file`; events / max_events / late_t alone or over it. What was captured before is "
            "forgotten.";
        idParameter(start);
        {
            Json::Value& schema = start["requestBody"]["content"]["application/json"]["schema"];
            schema["type"] = "object";
            schema["properties"]["config"]["description"] = "The configuration object, or its JSON text";
            schema["properties"]["file"]["type"] = "string";
            schema["properties"]["file"]["description"] = "A configuration file on the emulator's host";
            schema["properties"]["events"]["description"] =
                "missed, guard_busy, late: an array or a comma-separated string (default missed, guard_busy)";
            schema["properties"]["max_events"]["type"] = "integer";
            schema["properties"]["max_events"]["description"] = "Records kept, the newest (0..65536, default 256)";
            schema["properties"]["late_t"]["type"] = "integer";
            schema["properties"]["late_t"]["description"] =
                "late: an acceptance later than this many T-states after the rise (default 200; alone it turns late on)";
        }
        start["responses"]["200"]["description"] = statusFields;
        start["responses"]["400"]["description"] = "A bad configuration (unknown field, guard location, symbol)";
        start["responses"]["404"]["description"] = "No configuration file there";

        for (const char* op : {"stop", "reset"})
        {
            Json::Value& o = route(op, "post");
            o["summary"] = std::string(op) == "stop" ? "Stop the event capture (its events stay readable)"
                                                     : "Zero the frame INT counters and forget the captured events";
            o["tags"].append("Debug Commands");
            idParameter(o);
            o["responses"]["200"]["description"] = statusFields;
        }

        Json::Value& status = route("status", "get");
        status["summary"] = "The frame INT counters and the capture's state";
        status["tags"].append("Debug Commands");
        idParameter(status);
        status["responses"]["200"]["description"] = statusFields;

        Json::Value& report = route("report", "get");
        report["summary"] = "The counters, the newest captured events and where pulses were lost";
        report["tags"].append("Debug Commands");
        idParameter(report);
        {
            Json::Value parameter;
            parameter["name"] = "top";
            parameter["in"] = "query";
            parameter["required"] = false;
            parameter["schema"]["type"] = "integer";
            parameter["description"] = "At most this many events and places (default 20, at most 1000)";
            report["parameters"].append(parameter);
        }
        report["responses"]["200"]["description"] =
            "The status fields, events [{index, kind, frame, t, pc, page, page_name, label?, sp, iff1, iff2, im, halted, "
            "latency?, guards? {name: value}}] (oldest first), locations [{pc, page, page_name, label?, count}] (most "
            "first), text";
    }
