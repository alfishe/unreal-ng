    // Wait accounting (waits::Execute, docs/emulator/analysis/waits.md): the CPU time spent polling a status until it
    // changes (FT812 registers over the VDAC2 SPI, TS-Conf registers, the VDAC4 ESP link, user ports)
    {
        const auto idParameter = [](Json::Value& operation) {
            operation["parameters"][0]["name"] = "id";
            operation["parameters"][0]["in"] = "path";
            operation["parameters"][0]["required"] = true;
            operation["parameters"][0]["schema"]["type"] = "string";
        };
        const char* const prefix = "/api/v1/emulator/{id}/waits/";
        const auto route = [&](const char* op, const char* method) -> Json::Value& {
            return paths[std::string(prefix) + op][method];
        };
        const char* const statusFields =
            "on, settings {max_gap, sources [ft812 | tsconf | vdac4_link | port], ports [{port, mask}]}, frames, "
            "frame_tstates, wait_tstates, wait_share, last_frame_wait_tstates, last_frame_tstates, "
            "current_frame_wait_tstates, reads, statuses, untracked_reads, text";

        Json::Value& start = route("start", "post");
        start["summary"] = "Start the wait accounting (free until started)";
        start["tags"].append("Debug Commands");
        start["description"] =
            "Counts the CPU T-states between two reads of the same status that are at most max_gap apart while the "
            "status does not change, up to and including the read that sees the change: the time a program waits in "
            "a poll loop (a DMA busy bit, REG_DLSWAP, REG_CMD_READ, a link marker), which the frame cost counts as "
            "work. The counters start from zero. GET /frame_cost then adds last_frame.tstates_wait / tstates_work.";
        idParameter(start);
        {
            Json::Value& schema = start["requestBody"]["content"]["application/json"]["schema"];
            schema["type"] = "object";
            schema["properties"]["max_gap"]["type"] = "integer";
            schema["properties"]["max_gap"]["description"] =
                "CPU T-states between two reads of one poll loop (1..10000000, default 4096)";
            schema["properties"]["sources"]["description"] =
                "ft812, tsconf, vdac4_link, port or all: an array or a comma-separated string (default ft812, tsconf, "
                "vdac4_link; port is added when ports are named)";
            schema["properties"]["ports"]["description"] =
                "Ports to count, port[/mask]: an array or a comma-separated string, e.g. \"0x00FE/0x00FF\"";
        }
        start["responses"]["200"]["description"] = statusFields;
        start["responses"]["400"]["description"] = "An option that does not parse";

        for (const char* op : {"stop", "clear"})
        {
            Json::Value& o = route(op, "post");
            o["summary"] = std::string(op) == "stop" ? "Stop the wait accounting (its counters stay readable)"
                                                     : "Zero the wait counters (stays on or off)";
            o["tags"].append("Debug Commands");
            idParameter(o);
            o["responses"]["200"]["description"] = statusFields;
        }

        Json::Value& status = route("status", "get");
        status["summary"] = "The wait accounting's totals and the last frame's wait";
        status["tags"].append("Debug Commands");
        idParameter(status);
        status["responses"]["200"]["description"] = statusFields;

        Json::Value& report = route("report", "get");
        report["summary"] = "The statuses with most wait, with their PCs";
        report["tags"].append("Debug Commands");
        idParameter(report);
        {
            Json::Value parameter;
            parameter["name"] = "top";
            parameter["in"] = "query";
            parameter["required"] = false;
            parameter["schema"]["type"] = "integer";
            parameter["description"] = "At most this many statuses (default 20, at most 1000)";
            report["parameters"].append(parameter);
        }
        report["responses"]["200"]["description"] =
            "The status fields, top [{source, address, name, reads, wait_intervals, wait_tstates, wait_share, "
            "last_frame_wait_tstates, longest_wait_tstates, last_value, pcs [{pc, page, page_name, count, loop_tstates, where?}]}] (most wait first), "
            "text";
    }
