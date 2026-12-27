    // Breakpoint endpoints
    paths["/api/v1/emulator/{id}/breakpoints"]["get"]["summary"] = "List all breakpoints";
    paths["/api/v1/emulator/{id}/breakpoints"]["get"]["tags"].append("Debug Commands");
    paths["/api/v1/emulator/{id}/breakpoints"]["get"]["parameters"][0]["name"] = "id";
    paths["/api/v1/emulator/{id}/breakpoints"]["get"]["parameters"][0]["in"] = "path";
    paths["/api/v1/emulator/{id}/breakpoints"]["get"]["parameters"][0]["required"] = true;
    paths["/api/v1/emulator/{id}/breakpoints"]["get"]["parameters"][0]["schema"]["type"] = "string";
    paths["/api/v1/emulator/{id}/breakpoints"]["get"]["description"] =
        "Every breakpoint: id, type, address, the access flags, active, note, group; address_end for a range; page "
        "({kind, page}) and slot_only for a physical one; port_mask for a masked port; hit_mode, hit_target and the "
        "live hit_count; stop (false: it only counts). The user's breakpoints only: the ones the BASIC typer, the debugger adapters and steps own "
        "are left out unless all=true (then with owner and hidden). cpu=gs (a query parameter on every /breakpoints "
        "route, or the body's cpu): the sound card CPU's breakpoints (General Sound / NeoGS); cpu=ms the MultiSound "
        "card's General Sound; main (default) the machine's; another name is a 400.";
    paths["/api/v1/emulator/{id}/breakpoints"]["get"]["parameters"][1]["name"] = "all";
    paths["/api/v1/emulator/{id}/breakpoints"]["get"]["parameters"][1]["in"] = "query";
    paths["/api/v1/emulator/{id}/breakpoints"]["get"]["parameters"][1]["required"] = false;
    paths["/api/v1/emulator/{id}/breakpoints"]["get"]["parameters"][1]["schema"]["type"] = "boolean";
    paths["/api/v1/emulator/{id}/breakpoints"]["get"]["responses"]["200"]["description"] = "List of breakpoints";

    paths["/api/v1/emulator/{id}/breakpoints"]["post"]["summary"] = "Add breakpoint";
    paths["/api/v1/emulator/{id}/breakpoints"]["post"]["tags"].append("Debug Commands");
    paths["/api/v1/emulator/{id}/breakpoints"]["post"]["parameters"][0]["name"] = "id";
    paths["/api/v1/emulator/{id}/breakpoints"]["post"]["parameters"][0]["in"] = "path";
    paths["/api/v1/emulator/{id}/breakpoints"]["post"]["parameters"][0]["required"] = true;
    paths["/api/v1/emulator/{id}/breakpoints"]["post"]["parameters"][0]["schema"]["type"] = "string";
    paths["/api/v1/emulator/{id}/breakpoints"]["post"]["requestBody"]["content"]["application/json"]["schema"]["$ref"] =
        "#/components/schemas/AddBreakpointRequest";
    paths["/api/v1/emulator/{id}/breakpoints"]["post"]["description"] =
        "An execution, read, write, rw, port_in, port_out or port breakpoint: one address or a range (address_end); "
        "a memory address can be a label's name (\"Sparkles.End\": its CPU address), "
        "physical with 'page' (fires on that page through any slot that shows it; slot_only: through one slot), a port "
        "with a mask, a hit policy (hits / hit_mode + hit_target), stop: false to only count the hits. Errors name the field: a range ending before it "
        "starts, a page range leaving its page, a page the machine lacks, a mask on memory, a policy without a target. "
        "type event: a General Sound protocol breakpoint, 'event' its kind (int, nmi, reset, page, card_command, "
        "card_data, card_reply, dac_fetch, clock_change, dma_start, dma_done, gscfg0 on cpu gs; host_command, host_data, "
        "host_reply and the machine's cpu_int, cpu_reti, cpu_nmi, cpu_retn, machine_reset, divmmc_map, divmmc_unmap, esxdos_call, zxndma_start, zxndma_done (ZX Next), tsdma_start, tsdma_done (TS-Conf), pld_read, pld_write, pld_event (Sprinter), fdc_command, fdc_done, fdc_step, fdc_crc_error, fdc_rnf (WD1793, the +3's uPD765), tape_block_start, tape_block_end, tape_end (the tape), border_change, video_mode (the screen), bus_finding (a bus analyzer check; value the rule), int_accept, int_return (every model) on the main CPU), value / value_mask filter the byte. type chipreg: a sound chip's register write, "
        "'chip' ay, fm, saa, opl4, opl4wave, dac or cbl, 'address' the register (address_end a range), 'unit' one chip of "
        "the kind, value / value_mask the byte. 'condition' applies to memory, port, nextreg, copper, beam, magic and "
        "chipreg breakpoints. cpu gs: the card CPU's (execute, memory, port, event; conditions on its registers and "
        "memory).";
    paths["/api/v1/emulator/{id}/breakpoints"]["post"]["responses"]["201"]["description"] = "Breakpoint created";
    paths["/api/v1/emulator/{id}/breakpoints"]["post"]["responses"]["400"]["description"] =
        "Bad address or type, a page on a port breakpoint, a malformed page or one the machine does not have, a range "
        "that ends before it starts or leaves its page, a mask on a memory breakpoint, a hit policy without a target";
    paths["/api/v1/emulator/{id}/breakpoints"]["post"]["responses"]["201"]["content"]["application/json"]["schema"]
         ["$ref"] = "#/components/schemas/AddBreakpointResponse";

    paths["/api/v1/emulator/{id}/breakpoints"]["delete"]["summary"] = "Clear all breakpoints";
    paths["/api/v1/emulator/{id}/breakpoints"]["delete"]["tags"].append("Debug Commands");
    paths["/api/v1/emulator/{id}/breakpoints"]["delete"]["parameters"][0]["name"] = "id";
    paths["/api/v1/emulator/{id}/breakpoints"]["delete"]["parameters"][0]["in"] = "path";
    paths["/api/v1/emulator/{id}/breakpoints"]["delete"]["parameters"][0]["required"] = true;
    paths["/api/v1/emulator/{id}/breakpoints"]["delete"]["parameters"][0]["schema"]["type"] = "string";
    paths["/api/v1/emulator/{id}/breakpoints"]["delete"]["description"] =
        "Removes the user's breakpoints; the ones the BASIC typer, the debugger adapters and steps own stay.";
    paths["/api/v1/emulator/{id}/breakpoints"]["delete"]["responses"]["200"]["description"] = "All breakpoints cleared";

    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}"]["delete"]["summary"] = "Remove specific breakpoint";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}"]["delete"]["tags"].append("Debug Commands");
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}"]["delete"]["parameters"][0]["name"] = "id";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}"]["delete"]["parameters"][0]["in"] = "path";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}"]["delete"]["parameters"][0]["required"] = true;
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}"]["delete"]["parameters"][0]["schema"]["type"] = "string";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}"]["delete"]["parameters"][1]["name"] = "bp_id";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}"]["delete"]["parameters"][1]["in"] = "path";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}"]["delete"]["parameters"][1]["required"] = true;
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}"]["delete"]["parameters"][1]["schema"]["type"] = "integer";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}"]["delete"]["responses"]["200"]["description"] =
        "Breakpoint removed";

    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/enable"]["put"]["summary"] = "Enable breakpoint";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/enable"]["put"]["tags"].append("Debug Commands");
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/enable"]["put"]["parameters"][0]["name"] = "id";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/enable"]["put"]["parameters"][0]["in"] = "path";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/enable"]["put"]["parameters"][0]["required"] = true;
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/enable"]["put"]["parameters"][0]["schema"]["type"] = "string";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/enable"]["put"]["parameters"][1]["name"] = "bp_id";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/enable"]["put"]["parameters"][1]["in"] = "path";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/enable"]["put"]["parameters"][1]["required"] = true;
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/enable"]["put"]["parameters"][1]["schema"]["type"] = "integer";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/enable"]["put"]["responses"]["200"]["description"] =
        "Breakpoint enabled";

    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/disable"]["put"]["summary"] = "Disable breakpoint";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/disable"]["put"]["tags"].append("Debug Commands");
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/disable"]["put"]["parameters"][0]["name"] = "id";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/disable"]["put"]["parameters"][0]["in"] = "path";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/disable"]["put"]["parameters"][0]["required"] = true;
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/disable"]["put"]["parameters"][0]["schema"]["type"] = "string";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/disable"]["put"]["parameters"][1]["name"] = "bp_id";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/disable"]["put"]["parameters"][1]["in"] = "path";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/disable"]["put"]["parameters"][1]["required"] = true;
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/disable"]["put"]["parameters"][1]["schema"]["type"] = "integer";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/disable"]["put"]["responses"]["200"]["description"] =
        "Breakpoint disabled";

    paths["/api/v1/emulator/{id}/breakpoints/status"]["get"]["summary"] = "Get breakpoint status";
    paths["/api/v1/emulator/{id}/breakpoints/status"]["get"]["description"] =
        "Returns information about the last triggered breakpoint, including type (memory/port), address, and access "
        "mode; last_triggered_page ({kind, page}) when it is bound to a page; last_triggered_hit_count";
    paths["/api/v1/emulator/{id}/breakpoints/status"]["get"]["tags"].append("Debug Commands");
    paths["/api/v1/emulator/{id}/breakpoints/status"]["get"]["parameters"][0]["name"] = "id";
    paths["/api/v1/emulator/{id}/breakpoints/status"]["get"]["parameters"][0]["in"] = "path";
    paths["/api/v1/emulator/{id}/breakpoints/status"]["get"]["parameters"][0]["required"] = true;
    paths["/api/v1/emulator/{id}/breakpoints/status"]["get"]["parameters"][0]["schema"]["type"] = "string";
    paths["/api/v1/emulator/{id}/breakpoints/status"]["get"]["responses"]["200"]["description"] = "Breakpoint status";
    paths["/api/v1/emulator/{id}/breakpoints/status"]["get"]["responses"]["200"]["content"]["application/json"]
         ["schema"]["$ref"] = "#/components/schemas/BreakpointStatusResponse";

    // Hit counters (conditional-breakpoints design F5)
    paths["/api/v1/emulator/{id}/breakpoints/hits/reset"]["post"]["summary"] = "Reset breakpoint hit counters";
    paths["/api/v1/emulator/{id}/breakpoints/hits/reset"]["post"]["description"] =
        "hit_count back to 0: body {\"id\": N} for one breakpoint, no body (or no id) for all. A hit policy counts "
        "again from there.";
    paths["/api/v1/emulator/{id}/breakpoints/hits/reset"]["post"]["tags"].append("Debug Commands");
    paths["/api/v1/emulator/{id}/breakpoints/hits/reset"]["post"]["parameters"][0]["name"] = "id";
    paths["/api/v1/emulator/{id}/breakpoints/hits/reset"]["post"]["parameters"][0]["in"] = "path";
    paths["/api/v1/emulator/{id}/breakpoints/hits/reset"]["post"]["parameters"][0]["required"] = true;
    paths["/api/v1/emulator/{id}/breakpoints/hits/reset"]["post"]["parameters"][0]["schema"]["type"] = "string";
    paths["/api/v1/emulator/{id}/breakpoints/hits/reset"]["post"]["responses"]["200"]["description"] = "Counters reset";
    paths["/api/v1/emulator/{id}/breakpoints/hits/reset"]["post"]["responses"]["404"]["description"] = "No such breakpoint";

    // The per-hit record of a breakpoint that only counts (PLAN #122 V4): monitoring::Call breakpoint_hits
    {
        Json::Value& get = paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/hits"]["get"];
        get["summary"] = "A breakpoint's hits: the counts and the per-hit record";
        get["description"] =
            "hit_count (and match_count with a condition) of any breakpoint; for one that only counts (stop false) "
            "its per-hit record: log {capacity, keep (first / last), total (hits offered since the last reset), "
            "stored, dropped (after the first capacity, or overwritten), oldest (the oldest record index held)} and "
            "hits [{index, hit (the hit's number: hit_count after it; a hit policy records only the hits it passes), "
            "frame, t (the main CPU: T in the frame; a card CPU: its time since the frame's start in its unit), pc "
            "(the instruction: execute the one about to run, an access the one doing it), address (the address, "
            "port, event kind or chip register), value (an OUT's, an event's or a chip write's byte), kind (exec, "
            "read, write, port_in, port_out, event, machine_event, chipreg), cpu_time (a card CPU: its own clock)}], "
            "first_index, more, next_from. log is null for a breakpoint that stops or keeps no record. Read "
            "without pausing the machine; POST .../breakpoints/hits/reset empties the record with the count.";
        get["tags"].append("Debug Commands");
        const char* names[] = {"id", "bp_id", "cpu", "from", "limit"};
        const char* where[] = {"path", "path", "query", "query", "query"};
        const char* what[] = {"The emulator", "The breakpoint's id", "main (default), gs or ms",
                              "The first record index to return (default 0; below the oldest held: the oldest)",
                              "Hits at most (1..10000, default 100)"};
        for (int i = 0; i < 5; ++i)
        {
            get["parameters"][i]["name"] = names[i];
            get["parameters"][i]["in"] = where[i];
            get["parameters"][i]["required"] = i < 2;
            get["parameters"][i]["description"] = what[i];
            get["parameters"][i]["schema"]["type"] = i < 3 ? "string" : "integer";
        }
        get["responses"]["200"]["description"] = "The counts and the record";
        get["responses"]["400"]["description"] = "A bad cpu, from or limit";
        get["responses"]["404"]["description"] = "No such breakpoint";
    }

    // Breakpoints by selection (BreakpointSelection), groups and notes (debug tools: use cases D4.5)
    paths["/api/v1/emulator/{id}/breakpoints/active"]["get"]["summary"] = "Whether a selection of breakpoints is on";
    paths["/api/v1/emulator/{id}/breakpoints/active"]["get"]["description"] =
        "select (query; default all): all, an id, a kind (exec, read, write, mem, port, in, out, nextreg, nextreg_read, nextreg_write, beam, copper, magic, keyboard) or group:<name>. Answers select, ids, selected and active (true: all of them on; null: none selected). The user's breakpoints only.";
    paths["/api/v1/emulator/{id}/breakpoints/active"]["get"]["tags"].append("Debug Commands");
    paths["/api/v1/emulator/{id}/breakpoints/active"]["get"]["parameters"][0]["name"] = "id";
    paths["/api/v1/emulator/{id}/breakpoints/active"]["get"]["parameters"][0]["in"] = "path";
    paths["/api/v1/emulator/{id}/breakpoints/active"]["get"]["parameters"][0]["required"] = true;
    paths["/api/v1/emulator/{id}/breakpoints/active"]["get"]["parameters"][0]["schema"]["type"] = "string";
    paths["/api/v1/emulator/{id}/breakpoints/active"]["get"]["parameters"][1]["name"] = "select";
    paths["/api/v1/emulator/{id}/breakpoints/active"]["get"]["parameters"][1]["in"] = "query";
    paths["/api/v1/emulator/{id}/breakpoints/active"]["get"]["parameters"][1]["required"] = false;
    paths["/api/v1/emulator/{id}/breakpoints/active"]["get"]["parameters"][1]["schema"]["type"] = "string";
    paths["/api/v1/emulator/{id}/breakpoints/active"]["get"]["responses"]["200"]["description"] = "The selection";
    paths["/api/v1/emulator/{id}/breakpoints/active"]["get"]["responses"]["400"]["description"] = "A selection that does not parse";

    paths["/api/v1/emulator/{id}/breakpoints/active"]["put"]["summary"] = "Switch a selection of breakpoints on or off";
    paths["/api/v1/emulator/{id}/breakpoints/active"]["put"]["description"] =
        "Body {select, active}: select is all, an id, a kind (exec, read, write, mem, port, in, out, nextreg, nextreg_read, nextreg_write, beam, copper, magic, keyboard) or group:<name> (or id / kind / group alone; none: all); active true, false or \"toggle\" (all on when one is off, else all off). One repaint for the whole selection. Answers select, ids, selected, changed, active.";
    paths["/api/v1/emulator/{id}/breakpoints/active"]["put"]["tags"].append("Debug Commands");
    paths["/api/v1/emulator/{id}/breakpoints/active"]["put"]["parameters"][0]["name"] = "id";
    paths["/api/v1/emulator/{id}/breakpoints/active"]["put"]["parameters"][0]["in"] = "path";
    paths["/api/v1/emulator/{id}/breakpoints/active"]["put"]["parameters"][0]["required"] = true;
    paths["/api/v1/emulator/{id}/breakpoints/active"]["put"]["parameters"][0]["schema"]["type"] = "string";
    paths["/api/v1/emulator/{id}/breakpoints/active"]["put"]["requestBody"]["content"]["application/json"]["schema"]["type"] = "object";
    paths["/api/v1/emulator/{id}/breakpoints/active"]["put"]["requestBody"]["content"]["application/json"]["schema"]["properties"]["select"]["type"] = "string";
    paths["/api/v1/emulator/{id}/breakpoints/active"]["put"]["requestBody"]["content"]["application/json"]["schema"]["properties"]["select"]["description"] = "The selection";
    paths["/api/v1/emulator/{id}/breakpoints/active"]["put"]["requestBody"]["content"]["application/json"]["schema"]["properties"]["active"]["type"] = "string";
    paths["/api/v1/emulator/{id}/breakpoints/active"]["put"]["requestBody"]["content"]["application/json"]["schema"]["properties"]["active"]["description"] = "true, false or toggle";
    paths["/api/v1/emulator/{id}/breakpoints/active"]["put"]["responses"]["200"]["description"] = "Switched";
    paths["/api/v1/emulator/{id}/breakpoints/active"]["put"]["responses"]["400"]["description"] = "A bad selection or active";
    paths["/api/v1/emulator/{id}/breakpoints/active"]["put"]["responses"]["404"]["description"] = "No breakpoint with that id";

    paths["/api/v1/emulator/{id}/breakpoints/remove"]["post"]["summary"] = "Remove a selection of breakpoints";
    paths["/api/v1/emulator/{id}/breakpoints/remove"]["post"]["description"] =
        "Body {select}: all, an id, a kind (exec, read, write, mem, port, in, out, nextreg, nextreg_read, nextreg_write, beam, copper, magic, keyboard) or group:<name> (none: all). Answers select and removed.";
    paths["/api/v1/emulator/{id}/breakpoints/remove"]["post"]["tags"].append("Debug Commands");
    paths["/api/v1/emulator/{id}/breakpoints/remove"]["post"]["parameters"][0]["name"] = "id";
    paths["/api/v1/emulator/{id}/breakpoints/remove"]["post"]["parameters"][0]["in"] = "path";
    paths["/api/v1/emulator/{id}/breakpoints/remove"]["post"]["parameters"][0]["required"] = true;
    paths["/api/v1/emulator/{id}/breakpoints/remove"]["post"]["parameters"][0]["schema"]["type"] = "string";
    paths["/api/v1/emulator/{id}/breakpoints/remove"]["post"]["requestBody"]["content"]["application/json"]["schema"]["type"] = "object";
    paths["/api/v1/emulator/{id}/breakpoints/remove"]["post"]["requestBody"]["content"]["application/json"]["schema"]["properties"]["select"]["type"] = "string";
    paths["/api/v1/emulator/{id}/breakpoints/remove"]["post"]["requestBody"]["content"]["application/json"]["schema"]["properties"]["select"]["description"] = "The selection";
    paths["/api/v1/emulator/{id}/breakpoints/remove"]["post"]["responses"]["200"]["description"] = "Removed";
    paths["/api/v1/emulator/{id}/breakpoints/remove"]["post"]["responses"]["400"]["description"] = "A bad selection";
    paths["/api/v1/emulator/{id}/breakpoints/remove"]["post"]["responses"]["404"]["description"] = "No breakpoint with that id";

    {
        const std::string e = "/api/v1/emulator/{id}/breakpoints/export";
        const std::string i = "/api/v1/emulator/{id}/breakpoints/import";
        auto idParam = [&](const std::string& path, const char* method) {
            Json::Value& p = paths[path][method]["parameters"][0];
            p["name"] = "id";
            p["in"] = "path";
            p["required"] = true;
            p["schema"]["type"] = "string";
        };
        paths[e]["get"]["summary"] = "Export the breakpoints as JSON";
        paths[e]["get"]["description"] =
            "The user breakpoints of every CPU (main, gs, ms) as the document {format: \"unreal-ng-breakpoints\", version: 1, breakpoints: [...]}; ids and hit counts are not kept. Query cpu keeps to one CPU, select to a selection (all, a kind, group:<name>).";
        paths[e]["get"]["tags"].append("Debug Commands");
        idParam(e, "get");
        paths[e]["get"]["parameters"][1]["name"] = "cpu";
        paths[e]["get"]["parameters"][1]["in"] = "query";
        paths[e]["get"]["parameters"][1]["schema"]["type"] = "string";
        paths[e]["get"]["parameters"][2]["name"] = "select";
        paths[e]["get"]["parameters"][2]["in"] = "query";
        paths[e]["get"]["parameters"][2]["schema"]["type"] = "string";
        paths[e]["get"]["responses"]["200"]["description"] = "The document";
        paths[e]["get"]["responses"]["400"]["description"] = "A bad cpu or selection";
        paths[e]["get"]["responses"]["404"]["description"] = "No such emulator, or a card CPU without its card (code cpu_unavailable)";

        paths[e]["post"]["summary"] = "Export the breakpoints to a JSON file";
        paths[e]["post"]["description"] = "Body {path, cpu?, select?}: writes the document to the file; answers {ok, path, count}. Without path answers the document.";
        paths[e]["post"]["tags"].append("Debug Commands");
        idParam(e, "post");
        Json::Value& es = paths[e]["post"]["requestBody"]["content"]["application/json"]["schema"];
        es["type"] = "object";
        es["properties"]["path"]["type"] = "string";
        es["properties"]["cpu"]["type"] = "string";
        es["properties"]["select"]["type"] = "string";
        paths[e]["post"]["responses"]["200"]["description"] = "Written";
        paths[e]["post"]["responses"]["400"]["description"] = "A bad cpu or selection";
        paths[e]["post"]["responses"]["500"]["description"] = "The file could not be written";

        paths[i]["post"]["summary"] = "Import breakpoints from JSON";
        paths[i]["post"]["description"] =
            "Body: the document, or {document | path, replace?, cpu?, select?}. Every entry in scope is checked first: one refused entry and nothing changes, the answer lists each in errors [{index, code, message}]. Else replace removes the scope's breakpoints, each entry is added with a new id; answers {ok, imported, removed, skipped, ids [{index, cpu, id}]}.";
        paths[i]["post"]["tags"].append("Debug Commands");
        idParam(i, "post");
        Json::Value& is = paths[i]["post"]["requestBody"]["content"]["application/json"]["schema"];
        is["type"] = "object";
        is["properties"]["format"]["type"] = "string";
        is["properties"]["version"]["type"] = "integer";
        is["properties"]["breakpoints"]["type"] = "array";
        is["properties"]["breakpoints"]["items"]["type"] = "object";
        is["properties"]["document"]["type"] = "object";
        is["properties"]["path"]["type"] = "string";
        is["properties"]["replace"]["type"] = "boolean";
        is["properties"]["cpu"]["type"] = "string";
        is["properties"]["select"]["type"] = "string";
        paths[i]["post"]["responses"]["200"]["description"] = "Imported";
        paths[i]["post"]["responses"]["400"]["description"] = "A refused document or entry (errors per entry); nothing imported";
        paths[i]["post"]["responses"]["404"]["description"] = "No such emulator, or an entry of a card CPU without its card (code cpu_unavailable)";
    }

    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/group"]["put"]["summary"] = "Move a breakpoint to a group";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/group"]["put"]["description"] =
        "Body {group}: the group (made on use); \"\" or \"default\": back to the default group. Answers the breakpoint.";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/group"]["put"]["tags"].append("Debug Commands");
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/group"]["put"]["parameters"][0]["name"] = "id";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/group"]["put"]["parameters"][0]["in"] = "path";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/group"]["put"]["parameters"][0]["required"] = true;
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/group"]["put"]["parameters"][0]["schema"]["type"] = "string";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/group"]["put"]["parameters"][1]["name"] = "bp_id";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/group"]["put"]["parameters"][1]["in"] = "path";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/group"]["put"]["parameters"][1]["required"] = true;
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/group"]["put"]["parameters"][1]["schema"]["type"] = "integer";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/group"]["put"]["requestBody"]["content"]["application/json"]["schema"]["type"] = "object";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/group"]["put"]["requestBody"]["content"]["application/json"]["schema"]["properties"]["group"]["type"] = "string";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/group"]["put"]["requestBody"]["content"]["application/json"]["schema"]["properties"]["group"]["description"] = "The group";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/group"]["put"]["responses"]["200"]["description"] = "The breakpoint";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/group"]["put"]["responses"]["400"]["description"] = "No group in the body";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/group"]["put"]["responses"]["404"]["description"] = "No such breakpoint";

    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/note"]["put"]["summary"] = "Set a breakpoint's note";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/note"]["put"]["description"] =
        "Body {note}: the annotation (\"\" clears it). Answers the breakpoint.";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/note"]["put"]["tags"].append("Debug Commands");
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/note"]["put"]["parameters"][0]["name"] = "id";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/note"]["put"]["parameters"][0]["in"] = "path";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/note"]["put"]["parameters"][0]["required"] = true;
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/note"]["put"]["parameters"][0]["schema"]["type"] = "string";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/note"]["put"]["parameters"][1]["name"] = "bp_id";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/note"]["put"]["parameters"][1]["in"] = "path";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/note"]["put"]["parameters"][1]["required"] = true;
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/note"]["put"]["parameters"][1]["schema"]["type"] = "integer";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/note"]["put"]["requestBody"]["content"]["application/json"]["schema"]["type"] = "object";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/note"]["put"]["requestBody"]["content"]["application/json"]["schema"]["properties"]["note"]["type"] = "string";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/note"]["put"]["requestBody"]["content"]["application/json"]["schema"]["properties"]["note"]["description"] = "The note";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/note"]["put"]["responses"]["200"]["description"] = "The breakpoint";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/note"]["put"]["responses"]["400"]["description"] = "No note in the body";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/note"]["put"]["responses"]["404"]["description"] = "No such breakpoint";

    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/condition"]["put"]["summary"] = "Set a breakpoint's condition";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/condition"]["put"]["description"] =
        "Body {condition, dialect?}: an expression in the Unreal language (dialect \"c\": C precedence, decimal numbers); \"\" clears it. Checked against the breakpoint's trigger and refused with the reason (the old condition stays). Memory and port breakpoints only. Answers the breakpoint.";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/condition"]["put"]["tags"].append("Debug Commands");
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/condition"]["put"]["parameters"][0]["name"] = "id";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/condition"]["put"]["parameters"][0]["in"] = "path";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/condition"]["put"]["parameters"][0]["required"] = true;
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/condition"]["put"]["parameters"][0]["schema"]["type"] = "string";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/condition"]["put"]["parameters"][1]["name"] = "bp_id";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/condition"]["put"]["parameters"][1]["in"] = "path";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/condition"]["put"]["parameters"][1]["required"] = true;
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/condition"]["put"]["parameters"][1]["schema"]["type"] = "integer";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/condition"]["put"]["requestBody"]["content"]["application/json"]["schema"]["type"] = "object";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/condition"]["put"]["requestBody"]["content"]["application/json"]["schema"]["properties"]["condition"]["type"] = "string";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/condition"]["put"]["requestBody"]["content"]["application/json"]["schema"]["properties"]["condition"]["description"] = "The condition (\"\": none)";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/condition"]["put"]["requestBody"]["content"]["application/json"]["schema"]["properties"]["dialect"]["type"] = "string";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/condition"]["put"]["requestBody"]["content"]["application/json"]["schema"]["properties"]["dialect"]["description"] = "unreal (default) or c";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/condition"]["put"]["responses"]["200"]["description"] = "The breakpoint";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/condition"]["put"]["responses"]["400"]["description"] = "No condition in the body, or one that does not compile (the reason and its column)";
    paths["/api/v1/emulator/{id}/breakpoints/{bp_id}/condition"]["put"]["responses"]["404"]["description"] = "No such breakpoint";

