    // Peephole hints (peephole::Execute, docs/emulator/analysis/peephole.md): instructions that did work the code did
    // not need on every execution seen, ranked by what they would save
    {
        const auto idParameter = [](Json::Value& operation) {
            operation["parameters"][0]["name"] = "id";
            operation["parameters"][0]["in"] = "path";
            operation["parameters"][0]["required"] = true;
            operation["parameters"][0]["schema"]["type"] = "string";
        };
        const char* const prefix = "/api/v1/emulator/{id}/peephole/";
        const auto route = [&](const char* op, const char* method) -> Json::Value& {
            return paths[std::string(prefix) + op][method];
        };
        const char* const statusFields =
            "active, max_sites, replay, profile, min_ratio, instructions, sites, dropped_sites, text";

        Json::Value& start = route("start", "post");
        start["summary"] = "Start the peephole analyzer (a CPU-step subscriber; free when off)";
        start["tags"].append("Debug Commands");
        start["description"] =
            "Watches LD r,n / LD r,r' / LD rr,nn / LD IX|IY,nn / INC|DEC rr / OR A / AND A / CALL : RET as they execute "
            "and counts per site how often the work was not needed. The sites seen so far stay unless reset=true or "
            "max_sites changes. profile / min_ratio become the report's defaults. replay=true counts TTD replay passes "
            "too (a recording analysed offline).";
        idParameter(start);
        {
            Json::Value& schema = start["requestBody"]["content"]["application/json"]["schema"];
            schema["type"] = "object";
            schema["properties"]["max_sites"]["type"] = "integer";
            schema["properties"]["max_sites"]["description"] = "Instruction sites kept (256..1048576, default 65536)";
            schema["properties"]["replay"]["type"] = "boolean";
            schema["properties"]["reset"]["type"] = "boolean";
            schema["properties"]["profile"]["type"] = "string";
            schema["properties"]["profile"]["enum"].append("speed");
            schema["properties"]["profile"]["enum"].append("size");
            schema["properties"]["profile"]["enum"].append("both");
            schema["properties"]["min_ratio"]["type"] = "number";
            schema["properties"]["min_ratio"]["description"] = "The share of executions a pattern must hold on (0..1, default 1)";
        }
        start["responses"]["200"]["description"] = statusFields;
        start["responses"]["400"]["description"] = "A value out of range";

        for (const char* op : {"stop", "reset"})
        {
            Json::Value& o = route(op, "post");
            o["summary"] = std::string(op) == "stop" ? "Stop the peephole analyzer (the sites stay readable)"
                                                     : "Forget every peephole site";
            o["tags"].append("Debug Commands");
            idParameter(o);
            o["responses"]["200"]["description"] = statusFields;
        }

        Json::Value& status = route("status", "get");
        status["summary"] = "The peephole analyzer's totals";
        status["tags"].append("Debug Commands");
        idParameter(status);
        status["responses"]["200"]["description"] = statusFields;

        Json::Value& report = route("report", "get");
        report["summary"] = "The peephole findings, ranked by what they would save";
        report["tags"].append("Debug Commands");
        idParameter(report);
        for (const char* name : {"top", "profile", "min_ratio", "smc"})
        {
            Json::Value parameter;
            parameter["name"] = name;
            parameter["in"] = "query";
            parameter["required"] = false;
            parameter["schema"]["type"] = std::string(name) == "top"       ? "integer"
                                          : std::string(name) == "min_ratio" ? "number"
                                          : std::string(name) == "smc"       ? "boolean"
                                                                             : "string";
            parameter["description"] = std::string(name) == "top"       ? "At most this many findings (default 20, at most 1000)"
                                       : std::string(name) == "profile"  ? "speed (T-states saved), size (bytes) or both"
                                       : std::string(name) == "min_ratio" ? "The share of executions a pattern must hold on"
                                                                          : "List the sites whose bytes changed too";
            report["parameters"].append(parameter);
        }
        report["responses"]["200"]["description"] =
            "The status fields, smc_sites, total_findings, saved_tstates, findings [{rule, address, page, page_name, "
            "label?, instruction, suggestion, why, executions, held, saved_t_each, saved_t, saved_bytes, link?, smc?}], "
            "notes, text. Rules: redundant_load, load_from_register, inc_dec, ld_half, ld_pair, rr_no_carry, "
            "carry_already_clear, call_ret";
    }
