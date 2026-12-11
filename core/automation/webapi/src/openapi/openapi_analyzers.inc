    // Analyzer Management endpoints
    paths["/api/v1/emulator/{id}/analyzers"]["get"]["summary"] = "List all analyzers";
    paths["/api/v1/emulator/{id}/analyzers"]["get"]["tags"].append("Analyzer Management");
    paths["/api/v1/emulator/{id}/analyzers"]["get"]["parameters"][0]["name"] = "id";
    paths["/api/v1/emulator/{id}/analyzers"]["get"]["parameters"][0]["in"] = "path";
    paths["/api/v1/emulator/{id}/analyzers"]["get"]["parameters"][0]["required"] = true;
    paths["/api/v1/emulator/{id}/analyzers"]["get"]["parameters"][0]["schema"]["type"] = "string";
    paths["/api/v1/emulator/{id}/analyzers"]["get"]["responses"]["200"]["description"] =
        "List of registered analyzers with status";

    paths["/api/v1/emulator/{id}/analyzer/{name}"]["get"]["summary"] = "Get analyzer status";
    paths["/api/v1/emulator/{id}/analyzer/{name}"]["get"]["tags"].append("Analyzer Management");
    paths["/api/v1/emulator/{id}/analyzer/{name}"]["get"]["parameters"][0]["name"] = "id";
    paths["/api/v1/emulator/{id}/analyzer/{name}"]["get"]["parameters"][0]["in"] = "path";
    paths["/api/v1/emulator/{id}/analyzer/{name}"]["get"]["parameters"][0]["required"] = true;
    paths["/api/v1/emulator/{id}/analyzer/{name}"]["get"]["parameters"][0]["schema"]["type"] = "string";
    paths["/api/v1/emulator/{id}/analyzer/{name}"]["get"]["parameters"][1]["name"] = "name";
    paths["/api/v1/emulator/{id}/analyzer/{name}"]["get"]["parameters"][1]["in"] = "path";
    paths["/api/v1/emulator/{id}/analyzer/{name}"]["get"]["parameters"][1]["required"] = true;
    paths["/api/v1/emulator/{id}/analyzer/{name}"]["get"]["parameters"][1]["description"] =
        "Analyzer name (e.g., trdos)";
    paths["/api/v1/emulator/{id}/analyzer/{name}"]["get"]["parameters"][1]["schema"]["type"] = "string";
    paths["/api/v1/emulator/{id}/analyzer/{name}"]["get"]["responses"]["200"]["description"] = "Analyzer status";

    paths["/api/v1/emulator/{id}/analyzer/{name}"]["put"]["summary"] = "Enable or disable analyzer";
    paths["/api/v1/emulator/{id}/analyzer/{name}"]["put"]["tags"].append("Analyzer Management");
    paths["/api/v1/emulator/{id}/analyzer/{name}"]["put"]["parameters"][0]["name"] = "id";
    paths["/api/v1/emulator/{id}/analyzer/{name}"]["put"]["parameters"][0]["in"] = "path";
    paths["/api/v1/emulator/{id}/analyzer/{name}"]["put"]["parameters"][0]["required"] = true;
    paths["/api/v1/emulator/{id}/analyzer/{name}"]["put"]["parameters"][0]["schema"]["type"] = "string";
    paths["/api/v1/emulator/{id}/analyzer/{name}"]["put"]["parameters"][1]["name"] = "name";
    paths["/api/v1/emulator/{id}/analyzer/{name}"]["put"]["parameters"][1]["in"] = "path";
    paths["/api/v1/emulator/{id}/analyzer/{name}"]["put"]["parameters"][1]["required"] = true;
    paths["/api/v1/emulator/{id}/analyzer/{name}"]["put"]["parameters"][1]["schema"]["type"] = "string";
    paths["/api/v1/emulator/{id}/analyzer/{name}"]["put"]["requestBody"]["content"]["application/json"]["schema"]
         ["properties"]["enabled"]["type"] = "boolean";
    paths["/api/v1/emulator/{id}/analyzer/{name}"]["put"]["requestBody"]["content"]["application/json"]["schema"]
         ["properties"]["enabled"]["description"] = "True to enable, false to disable";
    paths["/api/v1/emulator/{id}/analyzer/{name}"]["put"]["responses"]["200"]["description"] = "Analyzer state updated";

    paths["/api/v1/emulator/{id}/analyzer/{name}/events"]["get"]["summary"] = "Get analyzer events";
    paths["/api/v1/emulator/{id}/analyzer/{name}/events"]["get"]["tags"].append("Analyzer Management");
    paths["/api/v1/emulator/{id}/analyzer/{name}/events"]["get"]["description"] =
        "Retrieve captured events from an analyzer. Use limit query param to control count.";
    paths["/api/v1/emulator/{id}/analyzer/{name}/events"]["get"]["parameters"][0]["name"] = "id";
    paths["/api/v1/emulator/{id}/analyzer/{name}/events"]["get"]["parameters"][0]["in"] = "path";
    paths["/api/v1/emulator/{id}/analyzer/{name}/events"]["get"]["parameters"][0]["required"] = true;
    paths["/api/v1/emulator/{id}/analyzer/{name}/events"]["get"]["parameters"][0]["schema"]["type"] = "string";
    paths["/api/v1/emulator/{id}/analyzer/{name}/events"]["get"]["parameters"][1]["name"] = "name";
    paths["/api/v1/emulator/{id}/analyzer/{name}/events"]["get"]["parameters"][1]["in"] = "path";
    paths["/api/v1/emulator/{id}/analyzer/{name}/events"]["get"]["parameters"][1]["required"] = true;
    paths["/api/v1/emulator/{id}/analyzer/{name}/events"]["get"]["parameters"][1]["schema"]["type"] = "string";
    paths["/api/v1/emulator/{id}/analyzer/{name}/events"]["get"]["parameters"][2]["name"] = "limit";
    paths["/api/v1/emulator/{id}/analyzer/{name}/events"]["get"]["parameters"][2]["in"] = "query";
    paths["/api/v1/emulator/{id}/analyzer/{name}/events"]["get"]["parameters"][2]["required"] = false;
    paths["/api/v1/emulator/{id}/analyzer/{name}/events"]["get"]["parameters"][2]["description"] =
        "Maximum number of events to return (default: 100)";
    paths["/api/v1/emulator/{id}/analyzer/{name}/events"]["get"]["parameters"][2]["schema"]["type"] = "integer";
    paths["/api/v1/emulator/{id}/analyzer/{name}/events"]["get"]["responses"]["200"]["description"] =
        "List of analyzer events";

    paths["/api/v1/emulator/{id}/analyzer/{name}/events"]["delete"]["summary"] = "Clear analyzer events";
    paths["/api/v1/emulator/{id}/analyzer/{name}/events"]["delete"]["tags"].append("Analyzer Management");
    paths["/api/v1/emulator/{id}/analyzer/{name}/events"]["delete"]["parameters"][0]["name"] = "id";
    paths["/api/v1/emulator/{id}/analyzer/{name}/events"]["delete"]["parameters"][0]["in"] = "path";
    paths["/api/v1/emulator/{id}/analyzer/{name}/events"]["delete"]["parameters"][0]["required"] = true;
    paths["/api/v1/emulator/{id}/analyzer/{name}/events"]["delete"]["parameters"][0]["schema"]["type"] = "string";
    paths["/api/v1/emulator/{id}/analyzer/{name}/events"]["delete"]["parameters"][1]["name"] = "name";
    paths["/api/v1/emulator/{id}/analyzer/{name}/events"]["delete"]["parameters"][1]["in"] = "path";
    paths["/api/v1/emulator/{id}/analyzer/{name}/events"]["delete"]["parameters"][1]["required"] = true;
    paths["/api/v1/emulator/{id}/analyzer/{name}/events"]["delete"]["parameters"][1]["schema"]["type"] = "string";
    paths["/api/v1/emulator/{id}/analyzer/{name}/events"]["delete"]["responses"]["200"]["description"] =
        "Events cleared";

    // Analyzer session control endpoint
    paths["/api/v1/emulator/{id}/analyzer/{name}/session"]["post"]["summary"] = "Control analyzer session";
    paths["/api/v1/emulator/{id}/analyzer/{name}/session"]["post"]["tags"].append("Analyzer Management");
    paths["/api/v1/emulator/{id}/analyzer/{name}/session"]["post"]["description"] =
        "Activate or deactivate analyzer session. Activate clears event buffers for fresh capture.";
    paths["/api/v1/emulator/{id}/analyzer/{name}/session"]["post"]["parameters"][0]["name"] = "id";
    paths["/api/v1/emulator/{id}/analyzer/{name}/session"]["post"]["parameters"][0]["in"] = "path";
    paths["/api/v1/emulator/{id}/analyzer/{name}/session"]["post"]["parameters"][0]["required"] = true;
    paths["/api/v1/emulator/{id}/analyzer/{name}/session"]["post"]["parameters"][0]["schema"]["type"] = "string";
    paths["/api/v1/emulator/{id}/analyzer/{name}/session"]["post"]["parameters"][1]["name"] = "name";
    paths["/api/v1/emulator/{id}/analyzer/{name}/session"]["post"]["parameters"][1]["in"] = "path";
    paths["/api/v1/emulator/{id}/analyzer/{name}/session"]["post"]["parameters"][1]["required"] = true;
    paths["/api/v1/emulator/{id}/analyzer/{name}/session"]["post"]["parameters"][1]["description"] =
        "Analyzer name (e.g., trdos)";
    paths["/api/v1/emulator/{id}/analyzer/{name}/session"]["post"]["parameters"][1]["schema"]["type"] = "string";
    paths["/api/v1/emulator/{id}/analyzer/{name}/session"]["post"]["requestBody"]["content"]["application/json"]
         ["schema"]["properties"]["action"]["type"] = "string";
    paths["/api/v1/emulator/{id}/analyzer/{name}/session"]["post"]["requestBody"]["content"]["application/json"]
         ["schema"]["properties"]["action"]["enum"]
             .append("activate");
    paths["/api/v1/emulator/{id}/analyzer/{name}/session"]["post"]["requestBody"]["content"]["application/json"]
         ["schema"]["properties"]["action"]["enum"]
             .append("deactivate");
    paths["/api/v1/emulator/{id}/analyzer/{name}/session"]["post"]["requestBody"]["content"]["application/json"]
         ["schema"]["properties"]["action"]["description"] = "Session action: activate or deactivate";
    paths["/api/v1/emulator/{id}/analyzer/{name}/session"]["post"]["responses"]["200"]["description"] =
        "Session action completed";

    // Raw FDC events endpoint
    paths["/api/v1/emulator/{id}/analyzer/{name}/raw/fdc"]["get"]["summary"] = "Get raw FDC events";
    paths["/api/v1/emulator/{id}/analyzer/{name}/raw/fdc"]["get"]["tags"].append("Analyzer Management");
    paths["/api/v1/emulator/{id}/analyzer/{name}/raw/fdc"]["get"]["description"] =
        "Retrieve raw FDC port I/O events with Z80 CPU context. All values are JSON numbers.";
    paths["/api/v1/emulator/{id}/analyzer/{name}/raw/fdc"]["get"]["parameters"][0]["name"] = "id";
    paths["/api/v1/emulator/{id}/analyzer/{name}/raw/fdc"]["get"]["parameters"][0]["in"] = "path";
    paths["/api/v1/emulator/{id}/analyzer/{name}/raw/fdc"]["get"]["parameters"][0]["required"] = true;
    paths["/api/v1/emulator/{id}/analyzer/{name}/raw/fdc"]["get"]["parameters"][0]["schema"]["type"] = "string";
    paths["/api/v1/emulator/{id}/analyzer/{name}/raw/fdc"]["get"]["parameters"][1]["name"] = "name";
    paths["/api/v1/emulator/{id}/analyzer/{name}/raw/fdc"]["get"]["parameters"][1]["in"] = "path";
    paths["/api/v1/emulator/{id}/analyzer/{name}/raw/fdc"]["get"]["parameters"][1]["required"] = true;
    paths["/api/v1/emulator/{id}/analyzer/{name}/raw/fdc"]["get"]["parameters"][1]["schema"]["type"] = "string";
    paths["/api/v1/emulator/{id}/analyzer/{name}/raw/fdc"]["get"]["parameters"][2]["name"] = "limit";
    paths["/api/v1/emulator/{id}/analyzer/{name}/raw/fdc"]["get"]["parameters"][2]["in"] = "query";
    paths["/api/v1/emulator/{id}/analyzer/{name}/raw/fdc"]["get"]["parameters"][2]["required"] = false;
    paths["/api/v1/emulator/{id}/analyzer/{name}/raw/fdc"]["get"]["parameters"][2]["description"] =
        "Maximum number of events to return (default: 100)";
    paths["/api/v1/emulator/{id}/analyzer/{name}/raw/fdc"]["get"]["parameters"][2]["schema"]["type"] = "integer";
    paths["/api/v1/emulator/{id}/analyzer/{name}/raw/fdc"]["get"]["responses"]["200"]["description"] =
        "List of raw FDC events with Z80 main registers and 16-byte stack snapshot";

    // Raw breakpoint events endpoint
    paths["/api/v1/emulator/{id}/analyzer/{name}/raw/breakpoints"]["get"]["summary"] = "Get raw breakpoint events";
    paths["/api/v1/emulator/{id}/analyzer/{name}/raw/breakpoints"]["get"]["tags"].append("Analyzer Management");
    paths["/api/v1/emulator/{id}/analyzer/{name}/raw/breakpoints"]["get"]["description"] =
        "Retrieve raw breakpoint hit events with complete Z80 state. Includes main, alternate, index, and special "
        "registers. All values are JSON numbers.";
    paths["/api/v1/emulator/{id}/analyzer/{name}/raw/breakpoints"]["get"]["parameters"][0]["name"] = "id";
    paths["/api/v1/emulator/{id}/analyzer/{name}/raw/breakpoints"]["get"]["parameters"][0]["in"] = "path";
    paths["/api/v1/emulator/{id}/analyzer/{name}/raw/breakpoints"]["get"]["parameters"][0]["required"] = true;
    paths["/api/v1/emulator/{id}/analyzer/{name}/raw/breakpoints"]["get"]["parameters"][0]["schema"]["type"] = "string";
    paths["/api/v1/emulator/{id}/analyzer/{name}/raw/breakpoints"]["get"]["parameters"][1]["name"] = "name";
    paths["/api/v1/emulator/{id}/analyzer/{name}/raw/breakpoints"]["get"]["parameters"][1]["in"] = "path";
    paths["/api/v1/emulator/{id}/analyzer/{name}/raw/breakpoints"]["get"]["parameters"][1]["required"] = true;
    paths["/api/v1/emulator/{id}/analyzer/{name}/raw/breakpoints"]["get"]["parameters"][1]["schema"]["type"] = "string";
    paths["/api/v1/emulator/{id}/analyzer/{name}/raw/breakpoints"]["get"]["parameters"][2]["name"] = "limit";
    paths["/api/v1/emulator/{id}/analyzer/{name}/raw/breakpoints"]["get"]["parameters"][2]["in"] = "query";
    paths["/api/v1/emulator/{id}/analyzer/{name}/raw/breakpoints"]["get"]["parameters"][2]["required"] = false;
    paths["/api/v1/emulator/{id}/analyzer/{name}/raw/breakpoints"]["get"]["parameters"][2]["description"] =
        "Maximum number of events to return (default: 100)";
    paths["/api/v1/emulator/{id}/analyzer/{name}/raw/breakpoints"]["get"]["parameters"][2]["schema"]["type"] =
        "integer";
    paths["/api/v1/emulator/{id}/analyzer/{name}/raw/breakpoints"]["get"]["responses"]["200"]["description"] =
        "List of raw breakpoint events with full Z80 state (main, alternate, IX, IY, I, R) and 16-byte stack snapshot";

    // Coverage analyzer endpoints (executed-address map)
    paths["/api/v1/emulator/{id}/coverage/start"]["post"]["summary"] = "Start coverage recording";
    paths["/api/v1/emulator/{id}/coverage/start"]["post"]["tags"].append("Analyzers");
    paths["/api/v1/emulator/{id}/coverage/start"]["post"]["description"] =
        "Activate the coverage analyzer (bit map of executed Z80 addresses). Optional body: "
        "{\"clear\": true} resets recorded data on start (default true).";
    paths["/api/v1/emulator/{id}/coverage/start"]["post"]["parameters"][0]["name"] = "id";
    paths["/api/v1/emulator/{id}/coverage/start"]["post"]["parameters"][0]["in"] = "path";
    paths["/api/v1/emulator/{id}/coverage/start"]["post"]["parameters"][0]["required"] = true;
    paths["/api/v1/emulator/{id}/coverage/start"]["post"]["parameters"][0]["schema"]["type"] = "string";
    paths["/api/v1/emulator/{id}/coverage/start"]["post"]["requestBody"]["content"]["application/json"]["schema"]
         ["properties"]["clear"]["type"] = "boolean";
    paths["/api/v1/emulator/{id}/coverage/start"]["post"]["responses"]["200"]["description"] =
        "Coverage session started (active/recording/cleared flags)";

    paths["/api/v1/emulator/{id}/coverage/stop"]["post"]["summary"] = "Stop coverage recording";
    paths["/api/v1/emulator/{id}/coverage/stop"]["post"]["tags"].append("Analyzers");
    paths["/api/v1/emulator/{id}/coverage/stop"]["post"]["description"] =
        "Deactivate the coverage analyzer. Recorded data is retained for reading.";
    paths["/api/v1/emulator/{id}/coverage/stop"]["post"]["parameters"][0]["name"] = "id";
    paths["/api/v1/emulator/{id}/coverage/stop"]["post"]["parameters"][0]["in"] = "path";
    paths["/api/v1/emulator/{id}/coverage/stop"]["post"]["parameters"][0]["required"] = true;
    paths["/api/v1/emulator/{id}/coverage/stop"]["post"]["parameters"][0]["schema"]["type"] = "string";
    paths["/api/v1/emulator/{id}/coverage/stop"]["post"]["responses"]["200"]["description"] =
        "Coverage session stopped (executed_count/instructions retained)";

    paths["/api/v1/emulator/{id}/coverage/clear"]["post"]["summary"] = "Clear coverage data";
    paths["/api/v1/emulator/{id}/coverage/clear"]["post"]["tags"].append("Analyzers");
    paths["/api/v1/emulator/{id}/coverage/clear"]["post"]["description"] =
        "Reset the recorded executed-address data (pause the emulator first for a clean reset).";
    paths["/api/v1/emulator/{id}/coverage/clear"]["post"]["parameters"][0]["name"] = "id";
    paths["/api/v1/emulator/{id}/coverage/clear"]["post"]["parameters"][0]["in"] = "path";
    paths["/api/v1/emulator/{id}/coverage/clear"]["post"]["parameters"][0]["required"] = true;
    paths["/api/v1/emulator/{id}/coverage/clear"]["post"]["parameters"][0]["schema"]["type"] = "string";
    paths["/api/v1/emulator/{id}/coverage/clear"]["post"]["responses"]["200"]["description"] = "Coverage data cleared";

    paths["/api/v1/emulator/{id}/coverage"]["get"]["summary"] = "Read executed-address coverage";
    paths["/api/v1/emulator/{id}/coverage"]["get"]["tags"].append("Analyzers");
    paths["/api/v1/emulator/{id}/coverage"]["get"]["description"] =
        "Coverage statistics plus a compressed list of executed address ranges "
        "(start/end hex, size).";
    paths["/api/v1/emulator/{id}/coverage"]["get"]["parameters"][0]["name"] = "id";
    paths["/api/v1/emulator/{id}/coverage"]["get"]["parameters"][0]["in"] = "path";
    paths["/api/v1/emulator/{id}/coverage"]["get"]["parameters"][0]["required"] = true;
    paths["/api/v1/emulator/{id}/coverage"]["get"]["parameters"][0]["schema"]["type"] = "string";
    paths["/api/v1/emulator/{id}/coverage"]["get"]["parameters"][1]["name"] = "max_ranges";
    paths["/api/v1/emulator/{id}/coverage"]["get"]["parameters"][1]["in"] = "query";
    paths["/api/v1/emulator/{id}/coverage"]["get"]["parameters"][1]["required"] = false;
    paths["/api/v1/emulator/{id}/coverage"]["get"]["parameters"][1]["description"] =
        "Maximum number of ranges to return (default: 512, 0 = unlimited)";
    paths["/api/v1/emulator/{id}/coverage"]["get"]["parameters"][1]["schema"]["type"] = "integer";
    paths["/api/v1/emulator/{id}/coverage"]["get"]["responses"]["200"]["description"] =
        "Coverage report (executed_count/coverage_percent/ranges[]/truncated)";

    paths["/api/v1/emulator/{id}/coverage/gaps"]["get"]["summary"] = "Coverage gap analysis";
    paths["/api/v1/emulator/{id}/coverage/gaps"]["get"]["tags"].append("Analyzers");
    paths["/api/v1/emulator/{id}/coverage/gaps"]["get"]["description"] =
        "Address ranges within [start, end] that were never executed.";
    paths["/api/v1/emulator/{id}/coverage/gaps"]["get"]["parameters"][0]["name"] = "id";
    paths["/api/v1/emulator/{id}/coverage/gaps"]["get"]["parameters"][0]["in"] = "path";
    paths["/api/v1/emulator/{id}/coverage/gaps"]["get"]["parameters"][0]["required"] = true;
    paths["/api/v1/emulator/{id}/coverage/gaps"]["get"]["parameters"][0]["schema"]["type"] = "string";
    paths["/api/v1/emulator/{id}/coverage/gaps"]["get"]["parameters"][1]["name"] = "start";
    paths["/api/v1/emulator/{id}/coverage/gaps"]["get"]["parameters"][1]["in"] = "query";
    paths["/api/v1/emulator/{id}/coverage/gaps"]["get"]["parameters"][1]["required"] = false;
    paths["/api/v1/emulator/{id}/coverage/gaps"]["get"]["parameters"][1]["description"] =
        "Window start address, hex or decimal (default: 0x4000)";
    paths["/api/v1/emulator/{id}/coverage/gaps"]["get"]["parameters"][1]["schema"]["type"] = "string";
    paths["/api/v1/emulator/{id}/coverage/gaps"]["get"]["parameters"][2]["name"] = "end";
    paths["/api/v1/emulator/{id}/coverage/gaps"]["get"]["parameters"][2]["in"] = "query";
    paths["/api/v1/emulator/{id}/coverage/gaps"]["get"]["parameters"][2]["required"] = false;
    paths["/api/v1/emulator/{id}/coverage/gaps"]["get"]["parameters"][2]["description"] =
        "Window end address, hex or decimal (default: 0xFFFF)";
    paths["/api/v1/emulator/{id}/coverage/gaps"]["get"]["parameters"][2]["schema"]["type"] = "string";
    paths["/api/v1/emulator/{id}/coverage/gaps"]["get"]["parameters"][3]["name"] = "max_gaps";
    paths["/api/v1/emulator/{id}/coverage/gaps"]["get"]["parameters"][3]["in"] = "query";
    paths["/api/v1/emulator/{id}/coverage/gaps"]["get"]["parameters"][3]["required"] = false;
    paths["/api/v1/emulator/{id}/coverage/gaps"]["get"]["parameters"][3]["description"] =
        "Maximum number of gap ranges to return (default: 256)";
    paths["/api/v1/emulator/{id}/coverage/gaps"]["get"]["parameters"][3]["schema"]["type"] = "integer";
    paths["/api/v1/emulator/{id}/coverage/gaps"]["get"]["responses"]["200"]["description"] =
        "Gap ranges within the requested window (gaps[]/total_gap_bytes)";

    paths["/api/v1/emulator/{id}/coverage/export"]["post"]["summary"] = "Export coverage as a code execution map";
    paths["/api/v1/emulator/{id}/coverage/export"]["post"]["tags"].append("Analyzers");
    paths["/api/v1/emulator/{id}/coverage/export"]["post"]["description"] =
        "The executed instruction starts as a file another tool reads. format skoolkit-map: SkoolKit's code "
        "execution map (sna2ctl.py -m / sna2skool.py -m), one $HHHH line per instruction start, ascending. Body: "
        "format (default skoolkit-map), start / end (integer or \"0x...\" string, default 0x0000-0xFFFF), path (write the "
        "file; without it the map comes back in map), merge (true: add the addresses of the file at path).";
    paths["/api/v1/emulator/{id}/coverage/export"]["post"]["parameters"][0]["name"] = "id";
    paths["/api/v1/emulator/{id}/coverage/export"]["post"]["parameters"][0]["in"] = "path";
    paths["/api/v1/emulator/{id}/coverage/export"]["post"]["parameters"][0]["required"] = true;
    paths["/api/v1/emulator/{id}/coverage/export"]["post"]["parameters"][0]["schema"]["type"] = "string";
    paths["/api/v1/emulator/{id}/coverage/export"]["post"]["requestBody"]["required"] = false;
    {
        Json::Value& schema = paths["/api/v1/emulator/{id}/coverage/export"]["post"]["requestBody"]["content"]["application/json"]["schema"];
        schema["type"] = "object";
        schema["properties"]["format"]["type"] = "string";
        schema["properties"]["format"]["enum"].append("skoolkit-map");
        schema["properties"]["start"]["type"] = "string";
        schema["properties"]["end"]["type"] = "string";
        schema["properties"]["path"]["type"] = "string";
        schema["properties"]["merge"]["type"] = "boolean";
    }
    paths["/api/v1/emulator/{id}/coverage/export"]["post"]["responses"]["200"]["description"] =
        "format, start, end, count; map (no path) or path + merged";
    paths["/api/v1/emulator/{id}/coverage/export"]["post"]["responses"]["400"]["description"] = "Unknown format or option, bad address, file not writable";

    // AY register-write log endpoints (TurboSound tap)
    paths["/api/v1/emulator/{id}/ay/log"]["post"]["summary"] = "Control AY register-write log";
    paths["/api/v1/emulator/{id}/ay/log"]["post"]["tags"].append("Analyzers");
    paths["/api/v1/emulator/{id}/ay/log"]["post"]["description"] =
        "Manage the AY register-write log session. Records select/write/chip-switch events "
        "with PC, tacts and frame attribution for both TurboSound chips.";
    paths["/api/v1/emulator/{id}/ay/log"]["post"]["parameters"][0]["name"] = "id";
    paths["/api/v1/emulator/{id}/ay/log"]["post"]["parameters"][0]["in"] = "path";
    paths["/api/v1/emulator/{id}/ay/log"]["post"]["parameters"][0]["required"] = true;
    paths["/api/v1/emulator/{id}/ay/log"]["post"]["parameters"][0]["schema"]["type"] = "string";
    paths["/api/v1/emulator/{id}/ay/log"]["post"]["requestBody"]["content"]["application/json"]["schema"]
         ["properties"]["action"]["enum"].append("start");
    paths["/api/v1/emulator/{id}/ay/log"]["post"]["requestBody"]["content"]["application/json"]["schema"]
         ["properties"]["action"]["enum"].append("stop");
    paths["/api/v1/emulator/{id}/ay/log"]["post"]["requestBody"]["content"]["application/json"]["schema"]
         ["properties"]["action"]["enum"].append("clear");
    paths["/api/v1/emulator/{id}/ay/log"]["post"]["requestBody"]["content"]["application/json"]["schema"]
         ["properties"]["capacity"]["type"] = "integer";
    paths["/api/v1/emulator/{id}/ay/log"]["post"]["responses"]["200"]["description"] =
        "Log session updated (active/recording/capacity; stop reports entry_count/dropped)";

    paths["/api/v1/emulator/{id}/ay/log"]["get"]["summary"] = "Read AY register-write entries";
    paths["/api/v1/emulator/{id}/ay/log"]["get"]["tags"].append("Analyzers");
    paths["/api/v1/emulator/{id}/ay/log"]["get"]["description"] =
        "Read recorded AY entries (chronological) with per-register write statistics. "
        "tail=true returns the newest `limit` entries.";
    paths["/api/v1/emulator/{id}/ay/log"]["get"]["parameters"][0]["name"] = "id";
    paths["/api/v1/emulator/{id}/ay/log"]["get"]["parameters"][0]["in"] = "path";
    paths["/api/v1/emulator/{id}/ay/log"]["get"]["parameters"][0]["required"] = true;
    paths["/api/v1/emulator/{id}/ay/log"]["get"]["parameters"][0]["schema"]["type"] = "string";
    paths["/api/v1/emulator/{id}/ay/log"]["get"]["parameters"][1]["name"] = "limit";
    paths["/api/v1/emulator/{id}/ay/log"]["get"]["parameters"][1]["in"] = "query";
    paths["/api/v1/emulator/{id}/ay/log"]["get"]["parameters"][1]["required"] = false;
    paths["/api/v1/emulator/{id}/ay/log"]["get"]["parameters"][1]["schema"]["type"] = "integer";
    paths["/api/v1/emulator/{id}/ay/log"]["get"]["parameters"][2]["name"] = "offset";
    paths["/api/v1/emulator/{id}/ay/log"]["get"]["parameters"][2]["in"] = "query";
    paths["/api/v1/emulator/{id}/ay/log"]["get"]["parameters"][2]["required"] = false;
    paths["/api/v1/emulator/{id}/ay/log"]["get"]["parameters"][2]["schema"]["type"] = "integer";
    paths["/api/v1/emulator/{id}/ay/log"]["get"]["parameters"][3]["name"] = "tail";
    paths["/api/v1/emulator/{id}/ay/log"]["get"]["parameters"][3]["in"] = "query";
    paths["/api/v1/emulator/{id}/ay/log"]["get"]["parameters"][3]["required"] = false;
    paths["/api/v1/emulator/{id}/ay/log"]["get"]["parameters"][3]["description"] =
        "Read the newest `limit` entries instead of offset-based paging";
    paths["/api/v1/emulator/{id}/ay/log"]["get"]["parameters"][3]["schema"]["type"] = "boolean";
    paths["/api/v1/emulator/{id}/ay/log"]["get"]["responses"]["200"]["description"] =
        "Entries (index/frame/tacts/pc/port/chip/type/reg/value) + per-register stats";


    // Section timer (SectionTimerAnalyzer: entry / exit markers as exec taps, interrupts from int_accept / int_return)
    {
        Json::Value& op = paths["/api/v1/emulator/{id}/section-timer"]["post"];
        op["summary"] = "Start, stop or clear the section timer, or edit its marker pairs";
        op["tags"].append("Analyzer Management");
        op["description"] =
            "The time of code sections between marker addresses while the machine runs at full speed (no stop per "
            "marker). start: `sections` = NAME (the labels NAME and NAME.End) or name=ENTRY:EXIT[,EXIT] (labels or "
            "numbers #8000, $8000, 0x8000, 32768); none = every label X that has an X.End; name=ENTRY: (no exit) is a "
            "period section (each visit closes the previous turn); `@T` after a section sets its budget in T-states "
            "(default: the frame as the machine runs it when the pass closes). `spans_file` = an Inspeccy span "
            "statistics file whose spans join `sections` (page-qualified locations refused). `break_if` = "
            "[net:]NAME<op>T (op > < >= <= == !=) pauses at the exit of the pass that meets it. `extra` = taps with no "
            "action; `recursive` nests an entry of an open section instead of dropping the open pass; `frame_t` = "
            "T-states a frame for the global clock (0: the machine's); `capacity` = passes kept one by one (default "
            "100000; the statistics count them all). A pass's gross time is exit minus entry in global T-states "
            "(the CPU T-states of the closed frames, each at its scaled length, + t; with `frame_t` the old frame * "
            "frame_t + t); net = gross minus the interrupts that ran inside it (acknowledge to the return's "
            "end). stop disarms the taps, the results stay; clear drops them. Needs the feature sectiontimer (PUT "
            "/feature/sectiontimer {enabled: true} starts the timer with the default markers; off frees all its "
            "memory): every action but stop and clear answers 409 while it is off. Opcode markers: an LD r,r of one "
            "register in the code marks a section, by default op1 = LD B,B (#40) start / LD C,C (#49) end and op2 = "
            "LD D,D (#52) / LD E,E (#5B); `opcodes: false` leaves them out, `opcode_pairs` = [name=]START:END of #40 "
            "#49 #52 #5B #64 #6D #7F (or b c d e h l a), each opcode once. Never on Sprinter (its accelerator) or "
            "Next: asking for them there is a 400 with the reason. `stack: true` keeps the top 8 stack words of each "
            "pass. Live edits, also while it runs (unchanged sections keep their results, a changed or removed one "
            "loses them): add {kind: address | opcode, pair: name=ENTRY:EXIT[,EXIT] | [name=]START:END}, update "
            "{name, pair}, remove {name}, opcodes {enabled}. Answers the results without the passes, and `text` "
            "(start: the opcode markers line first; an edit: the pairs). 400 with the reason for an unknown label, "
            "no section, a bad condition or pair.";
        op["parameters"][0]["name"] = "id";
        op["parameters"][0]["in"] = "path";
        op["parameters"][0]["required"] = true;
        op["parameters"][0]["schema"]["type"] = "string";
        Json::Value& props = op["requestBody"]["content"]["application/json"]["schema"]["properties"];
        for (const char* action : {"start", "stop", "clear", "add", "update", "remove", "opcodes"})
            props["action"]["enum"].append(action);
        for (const char* list : {"sections", "extra", "break_if"})
        {
            props[list]["type"] = "array";
            props[list]["items"]["type"] = "string";
        }
        props["recursive"]["type"] = "boolean";
        props["frame_t"]["type"] = "integer";
        props["capacity"]["type"] = "integer";
        props["stack"]["type"] = "boolean";
        props["opcodes"]["type"] = "boolean";
        props["opcode_pairs"]["type"] = "array";
        props["opcode_pairs"]["items"]["type"] = "string";
        props["spans_file"]["type"] = "string";
        props["kind"]["type"] = "string";
        props["kind"]["enum"].append("address");
        props["kind"]["enum"].append("opcode");
        props["pair"]["type"] = "string";
        props["name"]["type"] = "string";
        props["enabled"]["type"] = "boolean";
        op["responses"]["200"]["description"] = "The results (as GET, without the passes)";
        op["responses"]["400"]["description"] = "The spec or the edit does not resolve";
        op["responses"]["409"]["description"] = "The feature sectiontimer is off";
    }
    {
        Json::Value& op = paths["/api/v1/emulator/{id}/section-timer"]["get"];
        op["summary"] = "The section timer's results";
        op["tags"].append("Analyzer Management");
        op["description"] =
            "Read at any time, running or paused. feature, active, frame_t, capacity, stack, sections[] {name, "
            "kind, text, entry + exits | start_opcode + end_opcode, count, min, max, avg, net_min, net_max, net_avg, "
            "interrupted, last, max_frame, max_t, max_tinframe, max_pc, starts (the first 8 distinct start "
            "addresses)}, passes[] [name, frame, t, elapsed, net, interrupts, sp, pc (the start marker's address), "
            "tinframe (t in TTD time: a ttd seek's tinframe)(, [8 stack words])] of the kept ones, oldest first, from `offset` (at most `limit`, default 1000, at most 10000), "
            "first (the number of passes[0] since the start), passes_total (all, the statistics count them), "
            "passes_kept (the ring: the last `capacity`), passes_overwritten, hits (marker hits), orphan (exits with "
            "no entry), dropped (passes left without their exit), open, stopped (the pass a break condition paused "
            "at: condition, section, frame, t, elapsed, net, interrupts, sp, pc, tinframe; or null), opcode_markers {enabled, "
            "allowed, reason, pairs, text}; `text=true` adds a table.";
        op["parameters"][0]["name"] = "id";
        op["parameters"][0]["in"] = "path";
        op["parameters"][0]["required"] = true;
        op["parameters"][0]["schema"]["type"] = "string";
        const char* query[] = {"offset", "limit", "text"};
        for (int i = 0; i < 3; i++)
        {
            op["parameters"][i + 1]["name"] = query[i];
            op["parameters"][i + 1]["in"] = "query";
            op["parameters"][i + 1]["schema"]["type"] = i < 2 ? "integer" : "boolean";
        }
        op["responses"]["200"]["description"] = "The results";
    }
    {
        Json::Value& op = paths["/api/v1/emulator/{id}/section-timer/markers"]["get"];
        op["summary"] = "The section timer's marker pairs";
        op["tags"].append("Analyzer Management");
        op["description"] =
            "The marker pairs now, address and opcode, with their names (the names update and remove take): "
            "feature, active, pairs[] {name, kind, text, entry + exits | start_opcode + end_opcode}, opcode_markers "
            "{enabled, allowed, reason, pairs, text} (on Sprinter and Next allowed is false with the reason), text.";
        op["parameters"][0]["name"] = "id";
        op["parameters"][0]["in"] = "path";
        op["parameters"][0]["required"] = true;
        op["parameters"][0]["schema"]["type"] = "string";
        op["responses"]["200"]["description"] = "The pairs and the opcode markers' state";
    }
