    // Live invariants (invariants::Execute, docs/emulator/analysis/invariants.md): rules checked by breakpoint taps
    // while the program runs, a record per violation, stop / fail actions
    {
        const auto idParameter = [](Json::Value& operation) {
            operation["parameters"][0]["name"] = "id";
            operation["parameters"][0]["in"] = "path";
            operation["parameters"][0]["required"] = true;
            operation["parameters"][0]["schema"]["type"] = "string";
        };
        const char* const prefix = "/api/v1/emulator/{id}/invariants/";
        const auto route = [&](const char* op, const char* method) -> Json::Value& {
            return paths[std::string(prefix) + op][method];
        };

        Json::Value& load = route("load", "post");
        load["summary"] = "Load live invariants (replaces the rules and the violations)";
        load["tags"].append("Debug Commands");
        load["description"] =
            "Rules: readonly (write taps over Z80 or physical page ranges), exec_only_in (execution outside the ranges), "
            "sp_within (SP between lo and hi, one violation per excursion), write_before_read (a byte read before it "
            "was written since the load; initial written | unwritten). on_violation record (default), stop (the "
            "machine stops; a direct run ends) or fail (stop, and a running test plan fails). Ranges: \"$8000-$9FFF\", "
            "\"ram2:$0000-$1FFF\", \"rom1\". Inspeccy .inv text (readonly8k / readonly16k) is accepted as rules.";
        idParameter(load);
        {
            Json::Value& schema = load["requestBody"]["content"]["application/json"]["schema"];
            schema["type"] = "object";
            schema["properties"]["file"]["type"] = "string";
            schema["properties"]["file"]["description"] = "A rule file on the emulator's host (JSON or .inv)";
            schema["properties"]["rules"]["description"] =
                "The rule document {version: 1, rules: [{name, kind, ranges | lo hi, initial?, on_violation?}], "
                "max_violations?, on_violation?}, or a rule file's text";
        }
        load["responses"]["200"]["description"] = "armed, source, max_violations, violations, rules, text (as list)";
        load["responses"]["400"]["description"] = "A rule that does not parse or cannot be armed (nothing stays armed)";
        load["responses"]["404"]["description"] = "No such file";

        Json::Value& list = route("list", "get");
        list["summary"] = "The loaded invariants with their violation counts";
        list["tags"].append("Debug Commands");
        idParameter(list);
        list["responses"]["200"]["description"] =
            "armed, source, max_violations, violations {total, recorded, dropped, failures}, rules [{name, kind, "
            "on_violation, violations, ranges | lo hi, initial?}], text";

        Json::Value& clear = route("clear", "post");
        clear["summary"] = "Remove the invariants, their taps and the violations";
        clear["tags"].append("Debug Commands");
        idParameter(clear);
        clear["responses"]["200"]["description"] = "As list, empty";

        Json::Value& violations = route("violations", "get");
        violations["summary"] = "The recorded violations";
        violations["tags"].append("Debug Commands");
        idParameter(violations);
        for (const char* name : {"since", "limit", "top"})
        {
            Json::Value parameter;
            parameter["name"] = name;
            parameter["in"] = "query";
            parameter["required"] = false;
            parameter["schema"]["type"] = "integer";
            parameter["description"] =
                std::string(name) == "since"   ? "The first record index (default 0)"
                : std::string(name) == "limit" ? "At most this many records (default 100, at most 10000)"
                                               : "The places shown, most violations first (default 10, 0..4096)";
            violations["parameters"].append(parameter);
        }
        violations["responses"]["200"]["description"] =
            "violations {total, recorded, dropped, failures}, places [{rule, bug, address | first_sp, page_name?, pc, "
            "count, first, last_frame}] (every violation counted by rule, address and instruction, most first), "
            "place_count, places_overflow, since, next, records [{index, rule, kind, bug, address, page?, page_name?, "
            "value?, pc, sp, frame, t}], text";
    }
