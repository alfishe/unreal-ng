    // Every JSON error reply (status >= 400) of the REST and WebSocket planes: the text and one code of a short list
    // (core/src/debugger/debugerror.h); the post-handling advice adds code where a handler gave none
    schemas["Error"]["type"] = "object";
    schemas["Error"]["properties"]["error"]["type"] = "string";
    schemas["Error"]["properties"]["message"]["type"] = "string";
    schemas["Error"]["properties"]["code"]["type"] = "string";
    for (const char* code : {"cpu_unavailable", "invalid_argument", "not_supported", "not_found", "not_paused",
                             "run_control_held", "revoked", "refused", "busy", "internal"})
        schemas["Error"]["properties"]["code"]["enum"].append(code);
    schemas["Error"]["properties"]["code"]["description"] =
        "cpu_unavailable: the card CPU named is not there; invalid_argument: a bad parameter; not_supported: the "
        "capability is not there for that CPU or space; not_found: no such object; not_paused: the action needs a "
        "paused machine; run_control_held / revoked: another client holds the machine, the session was revoked; "
        "refused: the machine refused the change; busy: try again; internal: anything else";

    schemas["EmulatorList"]["type"] = "object";
    schemas["EmulatorList"]["properties"]["emulators"]["type"] = "array";
    schemas["EmulatorList"]["properties"]["emulators"]["items"]["$ref"] = "#/components/schemas/EmulatorInfo";
    schemas["EmulatorList"]["properties"]["count"]["type"] = "integer";

    schemas["EmulatorInfo"]["type"] = "object";
    schemas["EmulatorInfo"]["properties"]["id"]["type"] = "string";
    schemas["EmulatorInfo"]["properties"]["id"]["description"] = "Emulator UUID";
    schemas["EmulatorInfo"]["properties"]["state"]["type"] = "string";
    schemas["EmulatorInfo"]["properties"]["state"]["enum"].append("initialized");
    schemas["EmulatorInfo"]["properties"]["state"]["enum"].append("running");
    schemas["EmulatorInfo"]["properties"]["state"]["enum"].append("paused");
    schemas["EmulatorInfo"]["properties"]["state"]["enum"].append("stopped");
    schemas["EmulatorInfo"]["properties"]["is_running"]["type"] = "boolean";
    schemas["EmulatorInfo"]["properties"]["is_paused"]["type"] = "boolean";
    schemas["EmulatorInfo"]["properties"]["is_debug"]["type"] = "boolean";
    schemas["EmulatorInfo"]["properties"]["symbolic_id"]["type"] = "string";
    schemas["EmulatorInfo"]["properties"]["symbolic_id"]["description"] =
        "The name given at create / start (\"symbolic_id\"), empty when none was given";
    // Machine identity block (P0-1): every lifecycle response carries it
    // ZX-Poly block: present only when the instance is a module of a ZX-Poly group
    schemas["EmulatorInfo"]["properties"]["zxpoly"]["type"] = "object";
    schemas["EmulatorInfo"]["properties"]["zxpoly"]["description"] =
        "Present on a ZX-Poly machine: module 0 is the master (the visible machine), 1-3 hidden slaves";
    schemas["EmulatorInfo"]["properties"]["zxpoly"]["properties"]["module"]["type"] = "integer";
    schemas["EmulatorInfo"]["properties"]["zxpoly"]["properties"]["master_id"]["type"] = "string";
    schemas["EmulatorInfo"]["properties"]["zxpoly"]["properties"]["locked"]["type"] = "boolean";
    schemas["EmulatorInfo"]["properties"]["zxpoly"]["properties"]["video_mode"]["type"] = "integer";
    schemas["EmulatorInfo"]["properties"]["model"]["type"] = "string";
    schemas["EmulatorInfo"]["properties"]["model"]["description"] = "Model short name (e.g. 'PENTAGON', '48K')";
    schemas["EmulatorInfo"]["properties"]["model_full_name"]["type"] = "string";
    schemas["EmulatorInfo"]["properties"]["model_full_name"]["description"] = "Human-readable model name";
    schemas["EmulatorInfo"]["properties"]["ram_kb"]["type"] = "integer";
    schemas["EmulatorInfo"]["properties"]["ram_kb"]["description"] = "Configured RAM in KB";
    schemas["EmulatorInfo"]["properties"]["video_mode"]["type"] = "string";
    schemas["EmulatorInfo"]["properties"]["video_mode"]["nullable"] = true;
    schemas["EmulatorInfo"]["properties"]["video_mode"]["description"] =
        "Active video mode name (null until the screen subsystem exists)";
    schemas["EmulatorInfo"]["properties"]["speed_multiplier"]["type"] = "number";
    schemas["EmulatorInfo"]["properties"]["speed_multiplier"]["description"] =
        "Guest Z80 clock over the base 3.5 MHz (machine turbo: 4 = 14 MHz on TS-Conf / ZX-Evo, 1.43 = Profi "
        "hi-res). Not the emulation speed: that is the host speed setting (GET /settings/speed)";
    schemas["EmulatorInfo"]["properties"]["config_folder"]["type"] = "string";
    schemas["EmulatorInfo"]["properties"]["config_folder"]["description"] = "Machine config folder under configs/";
    schemas["EmulatorInfo"]["properties"]["ram_power_on"]["type"] = "string";
    schemas["EmulatorInfo"]["properties"]["ram_power_on"]["enum"].append("random");
    schemas["EmulatorInfo"]["properties"]["ram_power_on"]["enum"].append("zero");
    schemas["EmulatorInfo"]["properties"]["ram_power_on"]["description"] =
        "RAM contents the machine was created with (random or zero; see CreateEmulatorRequest.ram_power_on)";

    schemas["BuildInfo"]["type"] = "object";
    schemas["BuildInfo"]["description"] = "Build fingerprint captured at CMake configure time";
    schemas["BuildInfo"]["properties"]["version"]["type"] = "string";
    schemas["BuildInfo"]["properties"]["git_branch"]["type"] = "string";
    schemas["BuildInfo"]["properties"]["git_commit"]["type"] = "string";
    schemas["BuildInfo"]["properties"]["build_type"]["type"] = "string";
    schemas["BuildInfo"]["properties"]["pid"]["type"] = "integer";
    schemas["BuildInfo"]["properties"]["pid"]["description"] =
        "The emulator's process id (GET /emulator/status): the WebAPI and the MCP port answer for one process";

    schemas["CreateEmulatorRequest"]["type"] = "object";
    schemas["CreateEmulatorRequest"]["properties"]["model"]["type"] = "string";
    schemas["CreateEmulatorRequest"]["properties"]["model"]["description"] =
        "Model short name; a model that cannot be created on this build fails with 400 (no fallback). A ZX-Poly "
        "configuration name (ZXPOLY-48K, ZXPOLY-128K, ZXPOLY-PENTAGON) creates the four-instance machine and "
        "returns its master";
    schemas["CreateEmulatorRequest"]["properties"]["ram_power_on"]["type"] = "string";
    schemas["CreateEmulatorRequest"]["properties"]["ram_power_on"]["enum"].append("random");
    schemas["CreateEmulatorRequest"]["properties"]["ram_power_on"]["enum"].append("zero");
    schemas["CreateEmulatorRequest"]["properties"]["ram_power_on"]["description"] =
        "RAM contents at creation: random (noise in RAM pages 5 and 7, the screen and the shadow screen, the way real DRAM powers up; every other page zero) or zero (every RAM page of the configuration reads 0 - reproducible runs for tests, benchmarks and scripted analysis). Default: [MISC] RAMPowerOn of the model's unreal.ini (RANDOM when unset)";

    schemas["CreateEmulatorRequest"]["properties"]["sound"]["type"] = "boolean";
    schemas["CreateEmulatorRequest"]["properties"]["sound"]["description"] =
        "false: the machine starts with the feature 'sound' off - no synthesis (the chips' registers and state are "
        "still tracked, so programs see the same machine), for runs nobody listens to. Default: [SOUND] Enabled of "
        "the model's unreal.ini (on when unset); the feature can be switched later as usual";

    schemas["CreateEmulatorRequest"]["properties"]["sprinter"]["type"] = "object";
    schemas["CreateEmulatorRequest"]["properties"]["sprinter"]["properties"]["bios"]["type"] = "string";
    schemas["CreateEmulatorRequest"]["properties"]["sprinter"]["properties"]["fast_start"]["type"] = "boolean";
    schemas["CreateEmulatorRequest"]["properties"]["sprinter"]["properties"]["accel_int_suspend"]["type"] = "boolean";
    schemas["CreateEmulatorRequest"]["properties"]["sprinter"]["properties"]["isa_slot1"]["type"] = "string";
    schemas["CreateEmulatorRequest"]["properties"]["sprinter"]["properties"]["isa_slot2"]["type"] = "string";
    schemas["CreateEmulatorRequest"]["properties"]["sprinter"]["description"] =
        "A SPRINTER's firmware and start options (core SprinterBios): bios = 3.04 | 3.06 | 3.07 or a file in rom/sprinter (or a path), fast_start (skip the PLD loader), accel_int_suspend (an INT acknowledge blocks accelerator operations), isa_slot1 / isa_slot2 (the card in ISA slot 1 / 2: none | ne2000 | zxbus | ram | el3c509b | sprinteresp | modem | dual16552 | wildsound | ultrags[:picomem][:stock] | moonsound[:picogus], fixed for the instance; a kind not built yet is refused in /state/isa); default: [ROM] SPRINTER and [SPRINTER] of the model's unreal.ini (shipped: 3.07). 400 on an unknown image";

    schemas["CreateEmulatorRequest"]["properties"]["slots"]["type"] = "object";
    schemas["CreateEmulatorRequest"]["properties"]["slots"]["additionalProperties"]["type"] = "string";
    schemas["CreateEmulatorRequest"]["properties"]["slots"]["description"] =
        "The new machine's slot set in the [SLOTS] key form, replacing its INI's (ZX-bus slots): {\"ay-socket\": "
        "\"none\", \"zxbus.1\": \"multisound\", \"zxbus.1.dip\": \"ym,saa,gs,sd\", \"builtin.covox\": \"off\"}; "
        "a set option may be an array. Conflicting entries refuse the machine (400 with every pair and its rule, Q8)";
    schemas["CreateEmulatorRequest"]["properties"]["profi"]["type"] = "object";
    schemas["CreateEmulatorRequest"]["properties"]["profi"]["properties"]["keyboard"]["type"] = "string";
    for (const char* value : {"default", "matrix", "xt", "xttable"})
        schemas["CreateEmulatorRequest"]["properties"]["profi"]["properties"]["keyboard"]["enum"].append(value);
    schemas["CreateEmulatorRequest"]["properties"]["profi"]["properties"]["zq3_mhz"]["type"] = "integer";
    schemas["CreateEmulatorRequest"]["properties"]["profi"]["properties"]["zq3_mhz"]["description"] =
        "v5: the third crystal ZQ3, 16-24 MHz, even ([PROFI] ZQ3MHz, default 20): the hi-res CPU clock is ZQ3 / 4, "
        "ZQ3 / 2 with TURBO";
    schemas["CreateEmulatorRequest"]["properties"]["profi"]["properties"]["ay_clock"]["type"] = "string";
    schemas["CreateEmulatorRequest"]["properties"]["profi"]["properties"]["ay_clock"]["enum"].append("old");
    schemas["CreateEmulatorRequest"]["properties"]["profi"]["properties"]["ay_clock"]["enum"].append("new");
    schemas["CreateEmulatorRequest"]["properties"]["profi"]["properties"]["ay_clock"]["description"] =
        "v5 jumper SB7 ([PROFI] AyClock): old = the AY at 1.5 MHz in hi-res (default), new = 1.75 MHz always";
    schemas["CreateEmulatorRequest"]["properties"]["profi"]["description"] =
        "A PROFI / PROFI3's keyboard ([PROFI] Keyboard=): matrix (the 40-key Spectrum matrix), xt (the PROFI-XT "
        "controller running its reconstructed firmware on the MCS-48 core: PC keys, F1-F10 / Home / End / PgUp / PgDn / "
        "Ins / Del as a letter + EXT on #BFFE bit 5, a Z80 wait per read while a key is held), xttable (the same "
        "controller from its key table, no MCU), default (the board's own: v5 xt, v3 matrix). The machine reports it as "
        "paging.profi_keyboard and GET .../keyboard keyboard_controller. 400 on an unknown name";

    // Settings Management schemas
    schemas["SettingsResponse"]["type"] = "object";
    schemas["SettingsResponse"]["description"] = "List of emulator settings";
    schemas["SettingsResponse"]["properties"]["settings"]["type"] = "object";
    schemas["SettingsResponse"]["properties"]["settings"]["additionalProperties"]["type"] = "object";
    schemas["SettingsResponse"]["properties"]["settings"]["description"] =
        "Grouped settings: io_acceleration (fast_tape, turbo_tape, fast_disk - the state in effect, so off "
        "while time-travel debugging holds them), turbo_mode (bool, the turbomode feature), speed (host speed "
        "multiplier 1, 2, 4, 8 or 16), effective_speed (read-only: host speed x the machine's hardware turbo, the CPU clock "
        "multiplier in effect), turbo_active (read-only: the engine runs unthrottled now - turbo_mode, or "
        "turbo tape warping a load), turbo_audio (bool, audio kept on in turbo mode), "
        "disk_interface (trdos_present, trdos_traps), audio (audio_rate - pinned rate "
        "or \"auto\" - core_rate_hz, the live core rate, and the sound character: ay_voicing "
        "(headphones | classic | flat | warm | tv | small_speaker), ay_punch (bool), ay_room (off | 15db ... 1db), beeper_punch (bool))";

    // Feature Management schemas
    schemas["FeaturesResponse"]["type"] = "object";
    schemas["FeaturesResponse"]["description"] = "List of all features";
    schemas["FeaturesResponse"]["properties"]["emulator_id"]["type"] = "string";
    schemas["FeaturesResponse"]["properties"]["features"]["type"] = "array";
    schemas["FeaturesResponse"]["properties"]["features"]["items"]["$ref"] = "#/components/schemas/FeatureInfo";

    schemas["FeatureInfo"]["type"] = "object";
    schemas["FeatureInfo"]["description"] = "Feature information";
    schemas["FeatureInfo"]["properties"]["id"]["type"] = "string";
    schemas["FeatureInfo"]["properties"]["enabled"]["type"] = "boolean";
    schemas["FeatureInfo"]["properties"]["description"]["type"] = "string";

    // Mouse Injection schemas (api/mouse_api.cpp)
    schemas["MouseState"]["type"] = "object";
    schemas["MouseState"]["description"] = "Kempston mouse state";
    schemas["MouseState"]["properties"]["available"]["type"] = "boolean";
    schemas["MouseState"]["properties"]["available"]["description"] = "A mouse device exists in this emulator";
    schemas["MouseState"]["properties"]["present"]["type"] = "boolean";
    schemas["MouseState"]["properties"]["present"]["description"] =
        "Mouse fitted; when false the guest reads the floating bus on the mouse ports";
    schemas["MouseState"]["properties"]["wheel_enabled"]["type"] = "boolean";
    schemas["MouseState"]["properties"]["x"]["type"] = "integer";
    schemas["MouseState"]["properties"]["x"]["description"] = "X counter 0..255";
    schemas["MouseState"]["properties"]["y"]["type"] = "integer";
    schemas["MouseState"]["properties"]["y"]["description"] = "Y counter 0..255";
    for (const char* button : {"left", "right", "middle"})
        schemas["MouseState"]["properties"]["buttons"]["properties"][button]["type"] = "boolean";
    schemas["MouseState"]["properties"]["buttons"]["type"] = "object";
    schemas["MouseState"]["properties"]["button_mask"]["type"] = "integer";
    schemas["MouseState"]["properties"]["button_mask"]["description"] =
        "Active-low internal mask (D0 left, D1 right, D2 middle); 255 = none pressed";
    schemas["MouseState"]["properties"]["wheel"]["type"] = "integer";
    schemas["MouseState"]["properties"]["wheel"]["description"] = "Wheel counter 0..15";
    schemas["MouseState"]["properties"]["ports"]["type"] = "object";
    schemas["MouseState"]["properties"]["ports"]["description"] = "Bytes IN returns from each port right now";
    for (const char* port : {"FADF", "FBDF", "FFDF"})
        schemas["MouseState"]["properties"]["ports"]["properties"][port]["type"] = "integer";
    schemas["MouseState"]["properties"]["pending_click"]["type"] = "object";
    schemas["MouseState"]["properties"]["pending_click"]["nullable"] = true;
    schemas["MouseState"]["properties"]["pending_click"]["properties"]["button"]["type"] = "string";
    schemas["MouseState"]["properties"]["pending_click"]["properties"]["frames_left"]["type"] = "integer";
    schemas["MouseState"]["properties"]["ttd_journal"]["type"] = "string";
    schemas["MouseState"]["properties"]["ttd_journal"]["enum"].append("supported");
    schemas["MouseState"]["properties"]["ttd_journal"]["enum"].append("unsupported");

    schemas["MouseState"]["properties"]["mouse_fitted"]["type"] = "boolean";
    schemas["MouseState"]["properties"]["mouse_fitted"]["description"] =
        "Some mouse device the machine's ports read is fitted; false: input is refused with 409";
    schemas["MouseState"]["properties"]["device"]["$ref"] = "#/components/schemas/MouseDevice";
    schemas["MouseState"]["properties"]["device"]["nullable"] = true;
    schemas["MouseState"]["properties"]["devices"]["type"] = "array";
    schemas["MouseState"]["properties"]["devices"]["items"]["$ref"] = "#/components/schemas/MouseDevice";
    schemas["MouseState"]["properties"]["queue"]["type"] = "object";
    schemas["MouseState"]["properties"]["queue"]["description"] = "Automation input waiting behind a glide";
    schemas["MouseState"]["properties"]["queue"]["properties"]["ops"]["type"] = "integer";
    schemas["MouseState"]["properties"]["queue"]["properties"]["glide_remaining"]["type"] = "object";

    schemas["MouseDevice"]["type"] = "object";
    schemas["MouseDevice"]["description"] = "One mouse device of the machine and what it gives the guest";
    schemas["MouseDevice"]["properties"]["id"]["type"] = "string";
    schemas["MouseDevice"]["properties"]["id"]["description"] = "kempston, sprinter, evo-ps2, amx";
    schemas["MouseDevice"]["properties"]["name"]["type"] = "string";
    schemas["MouseDevice"]["properties"]["kind"]["type"] = "string";
    for (const char* kind : {"kempston", "serial-microsoft", "ps2-avr", "amx-pio"})
        schemas["MouseDevice"]["properties"]["kind"]["enum"].append(kind);
    for (const char* flag : {"fitted", "in_use", "wheel"})
        schemas["MouseDevice"]["properties"][flag]["type"] = "boolean";
    for (const char* number : {"buttons", "x", "y", "button_mask"})
        schemas["MouseDevice"]["properties"][number]["type"] = "integer";
    schemas["MouseDevice"]["properties"]["ports"]["type"] = "object";
    schemas["MouseDevice"]["properties"]["ports"]["description"] = "What IN #FADF / #FBDF / #FFDF returns from it";
    schemas["MouseDevice"]["properties"]["serial"]["type"] = "object";
    schemas["MouseDevice"]["properties"]["serial"]["description"] =
        "Serial mouse: line baud, the UART receiver's baud / in tune / enabled, the packet in flight, motion "
        "pending, packets sent, bytes received, framing errors, the receive FIFO and overrun";
    schemas["MouseDevice"]["properties"]["ps2"]["type"] = "object";
    schemas["MouseDevice"]["properties"]["ps2"]["description"] = "PS/2 mouse on the AVR: connected, resolution";
    schemas["MouseDevice"]["properties"]["pio"]["type"] = "object";
    schemas["MouseDevice"]["properties"]["pio"]["description"] =
        "AMX mouse: the interface's Z80 PIO ports a (X, #1F) and b (Y, #3F) - mode, vector, data, interrupt_enabled, "
        "interrupt_pending, under_service - the mickeys not yet strobed (pending dx / dy), buttons_port (IN #DF) "
        "and strobes";

    schemas["MouseStatus"]["description"] = "Response from GET /mouse/status";
    schemas["MouseStatus"]["allOf"][0]["$ref"] = "#/components/schemas/MouseState";
    schemas["MouseStatus"]["allOf"][1]["type"] = "object";
    schemas["MouseStatus"]["allOf"][1]["properties"]["emulator_id"]["type"] = "string";
    schemas["MouseStatus"]["allOf"][1]["properties"]["warning"]["type"] = "string";
    schemas["MouseStatus"]["allOf"][1]["properties"]["routing"]["type"] = "object";
    schemas["MouseStatus"]["allOf"][1]["properties"]["routing"]["description"] =
        "Design Q4 answer: whether mouse port reads are decoded right now and why not";
    schemas["MouseStatus"]["allOf"][1]["properties"]["routing"]["properties"]["ports_decoded"]["type"] = "boolean";
    schemas["MouseStatus"]["allOf"][1]["properties"]["routing"]["properties"]["note"]["type"] = "string";

    schemas["MouseInjectResponse"]["type"] = "object";
    schemas["MouseInjectResponse"]["description"] =
        "Response from a mouse input POST: echoes the input fields plus the resulting state";
    schemas["MouseInjectResponse"]["properties"]["success"]["type"] = "boolean";
    schemas["MouseInjectResponse"]["properties"]["message"]["type"] = "string";
    schemas["MouseInjectResponse"]["properties"]["warning"]["type"] = "string";
    schemas["MouseInjectResponse"]["properties"]["warning"]["description"] =
        "Set when part of the input cannot reach the guest (no wheel fitted)";
    schemas["MouseInjectResponse"]["properties"]["queued"]["type"] = "boolean";
    schemas["MouseInjectResponse"]["properties"]["queued"]["description"] =
        "Accepted behind a glide still in progress; applied in order at frame ends";
    schemas["MouseInjectResponse"]["properties"]["state"]["$ref"] = "#/components/schemas/MouseState";
    schemas["FeatureInfo"]["properties"]["mode"]["type"] = "string";

    // Debug Commands schemas

    // Breakpoints List Response
    schemas["BreakpointsListResponse"]["type"] = "object";
    schemas["BreakpointsListResponse"]["description"] = "List of breakpoints";
    schemas["BreakpointsListResponse"]["properties"]["count"]["type"] = "integer";
    schemas["BreakpointsListResponse"]["properties"]["breakpoints"]["type"] = "array";
    schemas["BreakpointsListResponse"]["properties"]["breakpoints"]["items"]["$ref"] =
        "#/components/schemas/BreakpointInfo";

    // Script callbacks (callbacks_api.cpp): the fields of Lua's callbacks()
    {
        Json::Value& cb = schemas["ScriptCallback"];
        cb["type"] = "object";
        cb["description"] = "A Lua / Python callback and its statistics (absent fields: as in the Lua table)";
        const char* integers[] = {"id", "breakpoint", "budget_us", "ring", "pending", "hits", "dropped", "calls",
                                  "errors", "overruns", "total_us", "max_us", "p99_us", "last_overrun_frame",
                                  "last_overrun_us", "aborted", "instructions"};
        for (const char* name : integers)
            cb["properties"][name]["type"] = "integer";
        const char* strings[] = {"on", "mode", "role", "owner", "label", "target", "event", "policy", "state",
                                 "reason", "last_error"};
        for (const char* name : strings)
            cb["properties"][name]["type"] = "string";
        for (const char* name : {"tap", "breakpoint", "game_event"})
            cb["properties"]["on"]["enum"].append(name);
        for (const char* name : {"suspend", "disable", "ignore", "unpaced"})
            cb["properties"]["policy"]["enum"].append(name);
        for (const char* name : {"active", "suspended", "disabled"})
            cb["properties"]["state"]["enum"].append(name);
        for (const char* name : {"deferred", "frame", "sync"})
            cb["properties"]["mode"]["enum"].append(name);
        cb["properties"]["mode"]["description"] = "deferred: the script's thread; frame / sync: the hook state on the "
                                                  "emulation thread, at the frame end / inside the access";
        for (const char* name : {"view", "logic"})
            cb["properties"]["role"]["enum"].append(name);
        cb["properties"]["role"]["description"] = "Frame and sync: view (writes only with no time travel session) or "
                                                  "logic (writes at the next instruction boundary, recorded by time "
                                                  "travel and replayed without the call)";
        cb["properties"]["aborted"]["description"] = "Frame and sync: calls stopped by the instruction budget";
        cb["properties"]["instructions"]["description"] = "Frame and sync: the instruction budget of a call";
        cb["properties"]["target"]["description"] = "What it is called on: \"tap write #5C78 if MDT == 0\", \"breakpoint 3\", \"event died\"";
        cb["properties"]["reason"]["description"] = "Why it was suspended or disabled";
        cb["properties"]["breakpoint"]["description"] = "The tap's hidden breakpoint, or the breakpoint whose stops it follows";

        Json::Value& list = schemas["ScriptCallbackList"];
        list["type"] = "object";
        list["properties"]["count"]["type"] = "integer";
        Json::Value& hooks = list["properties"]["hooks"];
        hooks["type"] = "object";
        hooks["description"] = "Once there are frame or sync callbacks: the hooks' time per frame and the unpaced state";
        hooks["properties"]["unpaced"]["type"] = "boolean";
        for (const char* name : {"unpaced_spans", "last_frame_us", "max_frame_us", "frames_over_share", "frame_share_percent"})
            hooks["properties"][name]["type"] = "integer";
        list["properties"]["callbacks"]["type"] = "array";
        list["properties"]["callbacks"]["items"]["$ref"] = "#/components/schemas/ScriptCallback";

        Json::Value& result = schemas["ScriptCallbackResult"];
        result["type"] = "object";
        result["properties"]["status"]["type"] = "string";
        result["properties"]["message"]["type"] = "string";
        result["properties"]["callback"]["$ref"] = "#/components/schemas/ScriptCallback";
    }

    // Memory Breakpoint Info
    schemas["MemoryBreakpointInfo"]["type"] = "object";
    schemas["MemoryBreakpointInfo"]["description"] = "Memory breakpoint (execute/read/write)";
    schemas["MemoryBreakpointInfo"]["properties"]["id"]["type"] = "integer";
    schemas["MemoryBreakpointInfo"]["properties"]["type"]["type"] = "string";
    schemas["MemoryBreakpointInfo"]["properties"]["type"]["enum"].append("memory");
    schemas["MemoryBreakpointInfo"]["properties"]["address"]["type"] = "integer";
    schemas["MemoryBreakpointInfo"]["properties"]["execute"]["type"] = "boolean";
    schemas["MemoryBreakpointInfo"]["properties"]["read"]["type"] = "boolean";
    schemas["MemoryBreakpointInfo"]["properties"]["write"]["type"] = "boolean";
    schemas["MemoryBreakpointInfo"]["properties"]["active"]["type"] = "boolean";
    schemas["MemoryBreakpointInfo"]["properties"]["condition"]["type"] = "string";
    schemas["MemoryBreakpointInfo"]["properties"]["condition"]["description"] = "The condition in canonical (Unreal) form, when one is set";
    schemas["MemoryBreakpointInfo"]["properties"]["match_count"]["type"] = "integer";
    schemas["MemoryBreakpointInfo"]["properties"]["match_count"]["description"] = "With a condition: every match; hit_count counts those whose condition held";
    schemas["MemoryBreakpointInfo"]["properties"]["stop"]["type"] = "boolean";
    schemas["MemoryBreakpointInfo"]["properties"]["stop"]["description"] = "false: it only counts its hits, never stops";
    schemas["MemoryBreakpointInfo"]["properties"]["hit_log"]["type"] = "object";
    schemas["MemoryBreakpointInfo"]["properties"]["hit_log"]["nullable"] = true;
    schemas["MemoryBreakpointInfo"]["properties"]["hit_log"]["description"] =
        "stop false only: its per-hit record {capacity, keep} (GET .../breakpoints/{bp_id}/hits), null when it keeps none";
    schemas["MemoryBreakpointInfo"]["properties"]["condition_error"]["type"] = "string";
    schemas["MemoryBreakpointInfo"]["properties"]["condition_error"]["description"] = "Set when the condition failed to evaluate: the breakpoint is skipped (never stops) until enabled again or given a new condition";
    schemas["MemoryBreakpointInfo"]["properties"]["note"]["type"] = "string";
    schemas["MemoryBreakpointInfo"]["properties"]["group"]["type"] = "string";

    // Port Breakpoint Info
    schemas["PortBreakpointInfo"]["type"] = "object";
    schemas["PortBreakpointInfo"]["description"] = "Port breakpoint (in/out)";
    schemas["PortBreakpointInfo"]["properties"]["id"]["type"] = "integer";
    schemas["PortBreakpointInfo"]["properties"]["type"]["type"] = "string";
    schemas["PortBreakpointInfo"]["properties"]["type"]["enum"].append("port");
    schemas["PortBreakpointInfo"]["properties"]["address"]["type"] = "integer";
    schemas["PortBreakpointInfo"]["properties"]["address"]["description"] = "Port number";
    schemas["PortBreakpointInfo"]["properties"]["in"]["type"] = "boolean";
    schemas["PortBreakpointInfo"]["properties"]["out"]["type"] = "boolean";
    schemas["PortBreakpointInfo"]["properties"]["active"]["type"] = "boolean";
    schemas["PortBreakpointInfo"]["properties"]["condition"]["type"] = "string";
    schemas["PortBreakpointInfo"]["properties"]["condition"]["description"] = "The condition in canonical (Unreal) form, when one is set";
    schemas["PortBreakpointInfo"]["properties"]["match_count"]["type"] = "integer";
    schemas["PortBreakpointInfo"]["properties"]["match_count"]["description"] = "With a condition: every match; hit_count counts those whose condition held";
    schemas["PortBreakpointInfo"]["properties"]["stop"]["type"] = "boolean";
    schemas["PortBreakpointInfo"]["properties"]["stop"]["description"] = "false: it only counts its hits, never stops";
    schemas["PortBreakpointInfo"]["properties"]["hit_log"]["type"] = "object";
    schemas["PortBreakpointInfo"]["properties"]["hit_log"]["nullable"] = true;
    schemas["PortBreakpointInfo"]["properties"]["hit_log"]["description"] =
        "stop false only: its per-hit record {capacity, keep} (GET .../breakpoints/{bp_id}/hits), null when it keeps none";
    schemas["PortBreakpointInfo"]["properties"]["condition_error"]["type"] = "string";
    schemas["PortBreakpointInfo"]["properties"]["condition_error"]["description"] = "Set when the condition failed to evaluate: the breakpoint is skipped (never stops) until enabled again or given a new condition";
    schemas["PortBreakpointInfo"]["properties"]["note"]["type"] = "string";
    schemas["PortBreakpointInfo"]["properties"]["group"]["type"] = "string";

    // NextREG Breakpoint Info
    schemas["NextRegBreakpointInfo"]["type"] = "object";
    schemas["NextRegBreakpointInfo"]["description"] = "ZX Next register breakpoint (read through #253B / write by NEXTREG, #253B or the copper)";
    schemas["NextRegBreakpointInfo"]["properties"]["id"]["type"] = "integer";
    schemas["NextRegBreakpointInfo"]["properties"]["type"]["type"] = "string";
    schemas["NextRegBreakpointInfo"]["properties"]["type"]["enum"].append("nextreg");
    schemas["NextRegBreakpointInfo"]["properties"]["address"]["type"] = "integer";
    schemas["NextRegBreakpointInfo"]["properties"]["address"]["description"] = "NextREG number (0-255)";
    schemas["NextRegBreakpointInfo"]["properties"]["read"]["type"] = "boolean";
    schemas["NextRegBreakpointInfo"]["properties"]["write"]["type"] = "boolean";
    schemas["NextRegBreakpointInfo"]["properties"]["doors"]["type"] = "string";
    schemas["NextRegBreakpointInfo"]["properties"]["doors"]["description"] = "Doors a write may come through: nextreg, port, copper (comma separated)";
    schemas["NextRegBreakpointInfo"]["properties"]["value"]["type"] = "integer";
    schemas["NextRegBreakpointInfo"]["properties"]["value_mask"]["type"] = "integer";
    schemas["NextRegBreakpointInfo"]["properties"]["active"]["type"] = "boolean";
    schemas["NextRegBreakpointInfo"]["properties"]["note"]["type"] = "string";
    schemas["NextRegBreakpointInfo"]["properties"]["group"]["type"] = "string";

    // Beam and copper breakpoints (ZX Next)
    schemas["BeamBreakpointInfo"]["type"] = "object";
    schemas["BeamBreakpointInfo"]["description"] = "ZX Next beam breakpoint: stops when the beam passes line 'address' at pixel clock 'hc' (the copper's counters)";
    schemas["BeamBreakpointInfo"]["properties"]["id"]["type"] = "integer";
    schemas["BeamBreakpointInfo"]["properties"]["type"]["type"] = "string";
    schemas["BeamBreakpointInfo"]["properties"]["type"]["enum"].append("beam");
    schemas["BeamBreakpointInfo"]["properties"]["address"]["type"] = "integer";
    schemas["BeamBreakpointInfo"]["properties"]["address"]["description"] = "Line counter (0-511, NR #64 applied)";
    schemas["BeamBreakpointInfo"]["properties"]["hc"]["type"] = "integer";
    schemas["BeamBreakpointInfo"]["properties"]["active"]["type"] = "boolean";
    schemas["BeamBreakpointInfo"]["properties"]["note"]["type"] = "string";
    schemas["BeamBreakpointInfo"]["properties"]["group"]["type"] = "string";
    schemas["CopperBreakpointInfo"]["type"] = "object";
    schemas["CopperBreakpointInfo"]["description"] = "ZX Next copper breakpoint: stops when the copper completes the instruction at list index 'address' (a WAIT that became true, or a MOVE)";
    schemas["CopperBreakpointInfo"]["properties"]["id"]["type"] = "integer";
    schemas["CopperBreakpointInfo"]["properties"]["type"]["type"] = "string";
    schemas["CopperBreakpointInfo"]["properties"]["type"]["enum"].append("copper");
    schemas["CopperBreakpointInfo"]["properties"]["address"]["type"] = "integer";
    schemas["CopperBreakpointInfo"]["properties"]["address"]["description"] = "Copper list index (0-1023); address_end makes a range";
    schemas["CopperBreakpointInfo"]["properties"]["active"]["type"] = "boolean";
    schemas["CopperBreakpointInfo"]["properties"]["note"]["type"] = "string";
    schemas["CopperBreakpointInfo"]["properties"]["group"]["type"] = "string";

    // Keyboard Breakpoint Info
    schemas["KeyboardBreakpointInfo"]["type"] = "object";
    schemas["KeyboardBreakpointInfo"]["description"] = "Keyboard breakpoint (press/release)";
    schemas["KeyboardBreakpointInfo"]["properties"]["id"]["type"] = "integer";
    schemas["KeyboardBreakpointInfo"]["properties"]["type"]["type"] = "string";
    schemas["KeyboardBreakpointInfo"]["properties"]["type"]["enum"].append("keyboard");
    schemas["KeyboardBreakpointInfo"]["properties"]["address"]["type"] = "integer";
    schemas["KeyboardBreakpointInfo"]["properties"]["press"]["type"] = "boolean";
    schemas["KeyboardBreakpointInfo"]["properties"]["release"]["type"] = "boolean";
    schemas["KeyboardBreakpointInfo"]["properties"]["active"]["type"] = "boolean";
    schemas["KeyboardBreakpointInfo"]["properties"]["note"]["type"] = "string";
    schemas["KeyboardBreakpointInfo"]["properties"]["group"]["type"] = "string";

    // Generic BreakpointInfo (oneOf the above)
    schemas["BreakpointInfo"]["oneOf"][0]["$ref"] = "#/components/schemas/MemoryBreakpointInfo";
    schemas["BreakpointInfo"]["oneOf"][1]["$ref"] = "#/components/schemas/PortBreakpointInfo";
    schemas["BreakpointInfo"]["oneOf"][2]["$ref"] = "#/components/schemas/KeyboardBreakpointInfo";
    schemas["BreakpointInfo"]["oneOf"][3]["$ref"] = "#/components/schemas/NextRegBreakpointInfo";
    schemas["BreakpointInfo"]["oneOf"][4]["$ref"] = "#/components/schemas/BeamBreakpointInfo";
    schemas["MagicBreakpointInfo"]["type"] = "object";
    schemas["MagicBreakpointInfo"]["description"] = "ZX Next magic-opcode breakpoint: stops after the CPU ran ED FF (address 0xEDFF) or DD 01 (address 0xDD01); the opcode itself executes as on the hardware";
    schemas["MagicBreakpointInfo"]["properties"]["id"]["type"] = "integer";
    schemas["MagicBreakpointInfo"]["properties"]["type"]["type"] = "string";
    schemas["MagicBreakpointInfo"]["properties"]["type"]["enum"].append("magic");
    schemas["MagicBreakpointInfo"]["properties"]["address"]["type"] = "integer";
    schemas["MagicBreakpointInfo"]["properties"]["address"]["description"] = "The opcode word: 60927 (0xEDFF) or 56577 (0xDD01)";
    schemas["MagicBreakpointInfo"]["properties"]["active"]["type"] = "boolean";
    schemas["MagicBreakpointInfo"]["properties"]["note"]["type"] = "string";
    schemas["MagicBreakpointInfo"]["properties"]["group"]["type"] = "string";

    schemas["BreakpointInfo"]["oneOf"][5]["$ref"] = "#/components/schemas/CopperBreakpointInfo";
    schemas["BreakpointInfo"]["oneOf"][6]["$ref"] = "#/components/schemas/MagicBreakpointInfo";
    schemas["BreakpointInfo"]["discriminator"]["propertyName"] = "type";
    schemas["BreakpointInfo"]["discriminator"]["mapping"]["memory"] = "#/components/schemas/MemoryBreakpointInfo";
    schemas["BreakpointInfo"]["discriminator"]["mapping"]["port"] = "#/components/schemas/PortBreakpointInfo";
    schemas["BreakpointInfo"]["discriminator"]["mapping"]["keyboard"] = "#/components/schemas/KeyboardBreakpointInfo";
    schemas["BreakpointInfo"]["discriminator"]["mapping"]["nextreg"] = "#/components/schemas/NextRegBreakpointInfo";
    schemas["BreakpointInfo"]["discriminator"]["mapping"]["beam"] = "#/components/schemas/BeamBreakpointInfo";
    schemas["BreakpointInfo"]["discriminator"]["mapping"]["copper"] = "#/components/schemas/CopperBreakpointInfo";
    schemas["BreakpointInfo"]["discriminator"]["mapping"]["magic"] = "#/components/schemas/MagicBreakpointInfo";

    // Breakpoint Status Response (last triggered)
    schemas["BreakpointStatusResponse"]["type"] = "object";
    schemas["BreakpointStatusResponse"]["description"] = "Last triggered breakpoint information";
    schemas["BreakpointStatusResponse"]["properties"]["is_paused"]["type"] = "boolean";
    schemas["BreakpointStatusResponse"]["properties"]["breakpoints_count"]["type"] = "integer";
    schemas["BreakpointStatusResponse"]["properties"]["last_triggered_id"]["type"] = "integer";
    schemas["BreakpointStatusResponse"]["properties"]["last_triggered_id"]["nullable"] = true;
    schemas["BreakpointStatusResponse"]["properties"]["last_triggered_type"]["type"] = "string";
    schemas["BreakpointStatusResponse"]["properties"]["last_triggered_type"]["enum"].append("memory");
    schemas["BreakpointStatusResponse"]["properties"]["last_triggered_type"]["enum"].append("port");
    schemas["BreakpointStatusResponse"]["properties"]["last_triggered_type"]["enum"].append("keyboard");
    schemas["BreakpointStatusResponse"]["properties"]["last_triggered_type"]["enum"].append("nextreg");
    schemas["BreakpointStatusResponse"]["properties"]["last_triggered_type"]["enum"].append("beam");
    schemas["BreakpointStatusResponse"]["properties"]["last_triggered_type"]["enum"].append("copper");
    schemas["BreakpointStatusResponse"]["properties"]["last_triggered_type"]["enum"].append("magic");
    schemas["BreakpointStatusResponse"]["properties"]["last_triggered_address"]["type"] = "integer";
    schemas["BreakpointStatusResponse"]["properties"]["paused_by_breakpoint"]["type"] = "boolean";

    // Add Breakpoint Request
    schemas["AddBreakpointRequest"]["type"] = "object";
    schemas["AddBreakpointRequest"]["description"] = "Request to add a breakpoint";
    schemas["AddBreakpointRequest"]["required"].append("type");
    schemas["AddBreakpointRequest"]["properties"]["type"]["type"] = "string";
    schemas["AddBreakpointRequest"]["properties"]["type"]["description"] = "Breakpoint type";
    schemas["AddBreakpointRequest"]["properties"]["type"]["enum"].append("execution");
    schemas["AddBreakpointRequest"]["properties"]["type"]["enum"].append("read");
    schemas["AddBreakpointRequest"]["properties"]["type"]["enum"].append("write");
    schemas["AddBreakpointRequest"]["properties"]["type"]["enum"].append("port_in");
    schemas["AddBreakpointRequest"]["properties"]["type"]["enum"].append("port_out");
    schemas["AddBreakpointRequest"]["properties"]["type"]["enum"].append("rw");
    schemas["AddBreakpointRequest"]["properties"]["type"]["enum"].append("port");
    schemas["AddBreakpointRequest"]["properties"]["type"]["enum"].append("nextreg_write");
    schemas["AddBreakpointRequest"]["properties"]["type"]["enum"].append("nextreg_read");
    schemas["AddBreakpointRequest"]["properties"]["type"]["enum"].append("nextreg");
    schemas["AddBreakpointRequest"]["properties"]["type"]["enum"].append("beam");
    schemas["AddBreakpointRequest"]["properties"]["type"]["enum"].append("copper");
    schemas["AddBreakpointRequest"]["properties"]["type"]["enum"].append("magic_ed_ff");
    schemas["AddBreakpointRequest"]["properties"]["type"]["enum"].append("magic_dd_01");
    schemas["AddBreakpointRequest"]["properties"]["type"]["enum"].append("keyboard");
    schemas["AddBreakpointRequest"]["properties"]["key"]["type"] = "string";
    schemas["AddBreakpointRequest"]["properties"]["key"]["description"] =
        "Keyboard only: the key (space, enter, caps, symbol, a..z, 0..9; GET /keyboard/keys) or any (default). It stops "
        "on the first keyboard read (IN #xxFE) that sees the key change: the program's handling, not the host event";
    schemas["AddBreakpointRequest"]["properties"]["on"]["type"] = "string";
    schemas["AddBreakpointRequest"]["properties"]["on"]["enum"].append("press");
    schemas["AddBreakpointRequest"]["properties"]["on"]["enum"].append("release");
    schemas["AddBreakpointRequest"]["properties"]["on"]["enum"].append("both");
    schemas["AddBreakpointRequest"]["properties"]["on"]["description"] = "Keyboard only: the edge (default press)";
    schemas["AddBreakpointRequest"]["properties"]["hc"]["type"] = "integer";
    schemas["AddBreakpointRequest"]["properties"]["hc"]["description"] =
        "Beam only: the pixel clock in the row (0-511, default 0); 'address' is the line of the copper's counter";
    schemas["AddBreakpointRequest"]["properties"]["address"]["type"] = "integer";
    schemas["AddBreakpointRequest"]["properties"]["address"]["description"] =
        "Z80 address (0-65535) or port number (0-65535); with a page, its offset in the page is address & #3FFF. Required except for the magic_* types (the type names the opcode)";
    schemas["AddBreakpointRequest"]["properties"]["address_end"]["type"] = "integer";
    schemas["AddBreakpointRequest"]["properties"]["address_end"]["description"] =
        "Optional range end, inclusive (execution / read / write / rw). With a page the range stays inside one 16K "
        "page. The hot path checks a range as fast as one address, however many there are";
    schemas["AddBreakpointRequest"]["properties"]["slot_only"]["type"] = "boolean";
    schemas["AddBreakpointRequest"]["properties"]["slot_only"]["description"] =
        "With a page: fire only through the slot of 'address' (#0000/#4000/#8000/#C000), not wherever the page is "
        "mapped";
    schemas["AddBreakpointRequest"]["properties"]["port_mask"]["type"] = "integer";
    schemas["AddBreakpointRequest"]["properties"]["port_mask"]["description"] =
        "Ports only: match when (port & port_mask) == (address & port_mask); default #FFFF (exact). #00FF catches #FE "
        "on any high byte";
    schemas["AddBreakpointRequest"]["properties"]["doors"]["type"] = "string";
    schemas["AddBreakpointRequest"]["properties"]["doors"]["description"] =
        "NextREG only: the doors a write comes through - nextreg (the NEXTREG instructions), port (OUT #253B), copper (a "
        "copper MOVE); comma separated or an array; default all. A read always comes through port #253B";
    schemas["AddBreakpointRequest"]["properties"]["value"]["type"] = "integer";
    schemas["AddBreakpointRequest"]["properties"]["value"]["description"] =
        "NextREG only: stop only when the value written (or read) equals this (0-255); with value_mask, only the masked bits are compared";
    schemas["AddBreakpointRequest"]["properties"]["value_mask"]["type"] = "integer";
    schemas["AddBreakpointRequest"]["properties"]["value_mask"]["description"] =
        "NextREG only: (value & value_mask) == (value_param & value_mask); default #FF with a value";
    schemas["AddBreakpointRequest"]["properties"]["hits"]["type"] = "string";
    schemas["AddBreakpointRequest"]["properties"]["hits"]["description"] =
        "Hit policy as text: '5' (stop on the 5th hit only), '>=5' (from the 5th on), '%5' (every 5th); every "
        "matching access counts (hit_count). Same as hit_mode + hit_target";
    schemas["AddBreakpointRequest"]["properties"]["hit_mode"]["type"] = "string";
    schemas["AddBreakpointRequest"]["properties"]["hit_mode"]["enum"].append("always");
    schemas["AddBreakpointRequest"]["properties"]["hit_mode"]["enum"].append("equal");
    schemas["AddBreakpointRequest"]["properties"]["hit_mode"]["enum"].append("at_least");
    schemas["AddBreakpointRequest"]["properties"]["hit_mode"]["enum"].append("multiple");
    schemas["AddBreakpointRequest"]["properties"]["hit_target"]["type"] = "integer";
    schemas["AddBreakpointRequest"]["properties"]["hit_target"]["description"] =
        "The N of the hit policy (1 or more); alone it means hit_mode 'equal'";
    schemas["AddBreakpointRequest"]["properties"]["page"]["type"] = "object";
    schemas["AddBreakpointRequest"]["properties"]["page"]["properties"]["kind"]["type"] = "string";
    for (const char* kind : {"ram", "rom", "cache", "vram", "divmmc", "divmmcrom", "mfrom", "mfram"})
        schemas["AddBreakpointRequest"]["properties"]["page"]["properties"]["kind"]["enum"].append(kind);
    schemas["AddBreakpointRequest"]["properties"]["page"]["properties"]["page"]["type"] = "integer";
    schemas["AddBreakpointRequest"]["properties"]["page"]["description"] =
        "Optional for execution / read / write: {kind, page} as in the debugger protocol (the text form 'ram32' is "
        "accepted too; the ZX Next's DivMMC and Multiface: {kind: divmmc, page: 0-15}, divmmcrom, mfrom, mfram). A physical breakpoint: it fires on that page at offset address & #3FFF through whatever slot "
        "shows the page (slot_only: only through the slot of address); 400 for a page the machine does not have";
    schemas["AddBreakpointRequest"]["properties"]["stop"]["type"] = "boolean";
    schemas["AddBreakpointRequest"]["properties"]["hit_log"]["type"] = "integer";
    schemas["AddBreakpointRequest"]["properties"]["hit_log"]["description"] =
        "stop false only: the hits its per-hit record keeps (frame, t, pc, address, value; GET "
        ".../breakpoints/{bp_id}/hits), 0..100000, default 1000; 0 keeps none. With stop true only 0 is accepted";
    schemas["AddBreakpointRequest"]["properties"]["hit_log_keep"]["type"] = "string";
    schemas["AddBreakpointRequest"]["properties"]["hit_log_keep"]["description"] =
        "first (default: the first hit_log hits, later ones only counted) or last (the newest, older ones overwritten)";
    schemas["AddBreakpointRequest"]["properties"]["stop"]["description"] =
        "false: the breakpoint only counts its hits (hit_count, after the condition and the hit policy) and never stops "
        "the machine; memory, ports, machine events and chip registers. Default true";
    schemas["AddBreakpointRequest"]["properties"]["condition"]["type"] = "string";
    schemas["AddBreakpointRequest"]["properties"]["condition"]["description"] =
        "Memory and port breakpoints: stop only when this expression holds (Unreal language: registers, flags, "
        "M(addr), W(addr), access operands RD WR VAL PORT, FRAME, PG0-3, labels; numbers decimal, hex as #FF, $FF or 0xFF). "
        "Compiled and checked against the trigger here: 400 with the reason and its column";
    schemas["AddBreakpointRequest"]["properties"]["condition_dialect"]["type"] = "string";
    schemas["AddBreakpointRequest"]["properties"]["condition_dialect"]["description"] =
        "unreal (default) or c (C precedence, decimal numbers); the canonical form shown back is always Unreal";
    schemas["AddBreakpointRequest"]["properties"]["note"]["type"] = "string";
    schemas["AddBreakpointRequest"]["properties"]["note"]["description"] = "Optional annotation";
    schemas["AddBreakpointRequest"]["properties"]["group"]["type"] = "string";
    schemas["AddBreakpointRequest"]["properties"]["group"]["description"] =
        "Optional group name (created on use; default 'default'). Groups are switched on and off together";

    // Add Breakpoint Response
    schemas["AddBreakpointResponse"]["type"] = "object";
    schemas["AddBreakpointResponse"]["description"] = "Response after adding a breakpoint";
    schemas["AddBreakpointResponse"]["properties"]["status"]["type"] = "string";
    schemas["AddBreakpointResponse"]["properties"]["id"]["type"] = "integer";
    schemas["AddBreakpointResponse"]["properties"]["id"]["description"] = "Assigned breakpoint ID";
    schemas["AddBreakpointResponse"]["properties"]["type"]["type"] = "string";
    schemas["AddBreakpointResponse"]["properties"]["address"]["type"] = "integer";
    schemas["AddBreakpointResponse"]["properties"]["page"]["type"] = "object";
    schemas["AddBreakpointResponse"]["properties"]["page"]["description"] = "The page condition, when one was given";
    schemas["AddBreakpointResponse"]["properties"]["address_end"]["type"] = "integer";
    schemas["AddBreakpointResponse"]["properties"]["slot_only"]["type"] = "boolean";
    schemas["AddBreakpointResponse"]["properties"]["port_mask"]["type"] = "integer";
    schemas["AddBreakpointResponse"]["properties"]["hit_mode"]["type"] = "string";
    schemas["AddBreakpointResponse"]["properties"]["hit_target"]["type"] = "integer";
    schemas["AddBreakpointResponse"]["properties"]["hit_count"]["type"] = "integer";
    schemas["AddBreakpointResponse"]["properties"]["stop"]["type"] = "boolean";
    schemas["AddBreakpointResponse"]["properties"]["hit_log"]["type"] = "object";
    schemas["AddBreakpointResponse"]["properties"]["hit_log"]["nullable"] = true;
    schemas["AddBreakpointResponse"]["properties"]["condition"]["type"] = "string";
    schemas["AddBreakpointResponse"]["properties"]["match_count"]["type"] = "integer";
    schemas["AddBreakpointResponse"]["properties"]["note"]["type"] = "string";
    schemas["AddBreakpointResponse"]["properties"]["group"]["type"] = "string";
    schemas["AddBreakpointResponse"]["properties"]["message"]["type"] = "string";

    // Memory State schemas
    schemas["MemoryStateResponse"]["type"] = "object";
    schemas["MemoryStateResponse"]["description"] = "Memory state overview";
    schemas["MemoryStateResponse"]["properties"]["total_ram"]["type"] = "integer";
    schemas["MemoryStateResponse"]["properties"]["total_rom"]["type"] = "integer";

    schemas["RAMStateResponse"]["type"] = "object";
    schemas["RAMStateResponse"]["description"] = "RAM state details";
    schemas["RAMStateResponse"]["properties"]["size"]["type"] = "integer";
    schemas["RAMStateResponse"]["properties"]["banks"]["type"] = "array";

    schemas["ROMStateResponse"]["type"] = "object";
    schemas["ROMStateResponse"]["description"] = "ROM state details";
    schemas["ROMStateResponse"]["properties"]["size"]["type"] = "integer";
    schemas["ROMStateResponse"]["properties"]["type"]["type"] = "string";

    // Screen State schemas
    schemas["ScreenStateResponse"]["type"] = "object";
    schemas["ScreenStateResponse"]["description"] = "Screen state overview";
    schemas["ScreenStateResponse"]["properties"]["mode"]["type"] = "string";
    schemas["ScreenStateResponse"]["properties"]["flash_enabled"]["type"] = "boolean";

    schemas["ScreenModeResponse"]["type"] = "object";
    schemas["ScreenModeResponse"]["description"] = "Screen mode information";
    schemas["ScreenModeResponse"]["properties"]["mode"]["type"] = "string";
    schemas["ScreenModeResponse"]["properties"]["resolution"]["type"] = "string";

    schemas["FlashStateResponse"]["type"] = "object";
    schemas["FlashStateResponse"]["description"] = "Flash state information";
    schemas["FlashStateResponse"]["properties"]["enabled"]["type"] = "boolean";
    schemas["FlashStateResponse"]["properties"]["phase"]["type"] = "integer";

    // Audio State schemas
    schemas["AYChipsResponse"]["type"] = "object";
    schemas["AYChipsResponse"]["description"] = "AY chips overview";
    schemas["AYChipsResponse"]["properties"]["chip_count"]["type"] = "integer";
    schemas["AYChipsResponse"]["properties"]["chips"]["type"] = "array";

    schemas["AYChipResponse"]["type"] = "object";
    schemas["AYChipResponse"]["description"] = "AY chip details";
    schemas["AYChipResponse"]["properties"]["chip_index"]["type"] = "integer";
    schemas["AYChipResponse"]["properties"]["registers"]["type"] = "array";

    schemas["AYRegisterResponse"]["type"] = "object";
    schemas["AYRegisterResponse"]["description"] = "AY chip register details";
    schemas["AYRegisterResponse"]["properties"]["register"]["type"] = "integer";
    schemas["AYRegisterResponse"]["properties"]["value"]["type"] = "integer";

    schemas["BeeperStateResponse"]["type"] = "object";
    schemas["BeeperStateResponse"]["description"] = "Beeper state";
    schemas["BeeperStateResponse"]["properties"]["enabled"]["type"] = "boolean";
    schemas["BeeperStateResponse"]["properties"]["value"]["type"] = "integer";

    schemas["GSStateResponse"]["type"] = "object";
    schemas["GSStateResponse"]["description"] = "General Sound state";
    schemas["GSStateResponse"]["properties"]["enabled"]["type"] = "boolean";
    schemas["GSStateResponse"]["properties"]["channels"]["type"] = "integer";

    schemas["CovoxStateResponse"]["type"] = "object";
    schemas["CovoxStateResponse"]["description"] = "Covox state";
    schemas["CovoxStateResponse"]["properties"]["enabled"]["type"] = "boolean";
    schemas["CovoxStateResponse"]["properties"]["value"]["type"] = "integer";

    schemas["AudioChannelsResponse"]["type"] = "object";
    schemas["AudioChannelsResponse"]["description"] = "Audio channels overview";
    schemas["AudioChannelsResponse"]["properties"]["channel_count"]["type"] = "integer";
    schemas["AudioChannelsResponse"]["properties"]["channels"]["type"] = "array";
    schemas["AudioChannelsResponse"]["properties"]["master"]["type"] = "object";
    schemas["AudioChannelsResponse"]["properties"]["master"]["description"] =
        "Master output state: muted, sample_rate_hz (live core rate - follows the "
        "settings audio_rate pin), channels, bit_depth";

    // Tape/Disk/Snapshot schemas
    schemas["TapeInfoResponse"]["type"] = "object";
    schemas["TapeInfoResponse"]["description"] = "Tape status information";
    schemas["TapeInfoResponse"]["properties"]["loaded"]["type"] = "boolean";
    schemas["TapeInfoResponse"]["properties"]["playing"]["type"] = "boolean";

    schemas["DiskInfoResponse"]["type"] = "object";
    schemas["DiskInfoResponse"]["description"] = "Disk drive status";
    schemas["DiskInfoResponse"]["properties"]["inserted"]["type"] = "boolean";
    schemas["DiskInfoResponse"]["properties"]["write_protected"]["type"] = "boolean";

    schemas["SnapshotInfoResponse"]["type"] = "object";
    schemas["SnapshotInfoResponse"]["description"] = "Snapshot status";
    schemas["SnapshotInfoResponse"]["properties"]["loaded"]["type"] = "boolean";
    schemas["SnapshotInfoResponse"]["properties"]["filename"]["type"] = "string";

    // Opcode Profiler schemas
    schemas["ProfilerStatusResponse"]["type"] = "object";
    schemas["ProfilerStatusResponse"]["description"] = "Opcode profiler status";
    schemas["ProfilerStatusResponse"]["properties"]["emulator_id"]["type"] = "string";
    schemas["ProfilerStatusResponse"]["properties"]["capturing"]["type"] = "boolean";
    schemas["ProfilerStatusResponse"]["properties"]["total_executions"]["type"] = "integer";
    schemas["ProfilerStatusResponse"]["properties"]["trace_size"]["type"] = "integer";
    schemas["ProfilerStatusResponse"]["properties"]["trace_capacity"]["type"] = "integer";
    schemas["ProfilerStatusResponse"]["properties"]["feature_enabled"]["type"] = "boolean";

    schemas["ProfilerCountersResponse"]["type"] = "object";
    schemas["ProfilerCountersResponse"]["description"] = "Opcode execution counters";
    schemas["ProfilerCountersResponse"]["properties"]["emulator_id"]["type"] = "string";
    schemas["ProfilerCountersResponse"]["properties"]["total_executions"]["type"] = "integer";
    schemas["ProfilerCountersResponse"]["properties"]["limit"]["type"] = "integer";
    schemas["ProfilerCountersResponse"]["properties"]["count"]["type"] = "integer";
    schemas["ProfilerCountersResponse"]["properties"]["counters"]["type"] = "array";
    schemas["ProfilerCountersResponse"]["properties"]["counters"]["items"]["$ref"] =
        "#/components/schemas/OpcodeCounter";

    schemas["OpcodeCounter"]["type"] = "object";
    schemas["OpcodeCounter"]["description"] = "Single opcode counter entry";
    schemas["OpcodeCounter"]["properties"]["prefix"]["type"] = "integer";
    schemas["OpcodeCounter"]["properties"]["prefix"]["description"] =
        "Prefix code (0=none, 0xCB, 0xDD, 0xED, 0xFD, 0xDDCB, 0xFDCB)";
    schemas["OpcodeCounter"]["properties"]["prefix_name"]["type"] = "string";
    schemas["OpcodeCounter"]["properties"]["opcode"]["type"] = "integer";
    schemas["OpcodeCounter"]["properties"]["count"]["type"] = "integer";

    schemas["ProfilerTraceResponse"]["type"] = "object";
    schemas["ProfilerTraceResponse"]["description"] = "Opcode execution trace";
    schemas["ProfilerTraceResponse"]["properties"]["emulator_id"]["type"] = "string";
    schemas["ProfilerTraceResponse"]["properties"]["trace_size"]["type"] = "integer";
    schemas["ProfilerTraceResponse"]["properties"]["requested_count"]["type"] = "integer";
    schemas["ProfilerTraceResponse"]["properties"]["returned_count"]["type"] = "integer";
    schemas["ProfilerTraceResponse"]["properties"]["trace"]["type"] = "array";
    schemas["ProfilerTraceResponse"]["properties"]["trace"]["items"]["$ref"] = "#/components/schemas/TraceEntry";

    schemas["TraceEntry"]["type"] = "object";
    schemas["TraceEntry"]["description"] = "Single trace entry";
    schemas["TraceEntry"]["properties"]["pc"]["type"] = "integer";
    schemas["TraceEntry"]["properties"]["prefix"]["type"] = "integer";
    schemas["TraceEntry"]["properties"]["opcode"]["type"] = "integer";
    schemas["TraceEntry"]["properties"]["flags"]["type"] = "integer";
    schemas["TraceEntry"]["properties"]["a"]["type"] = "integer";
    schemas["TraceEntry"]["properties"]["frame"]["type"] = "integer";
    schemas["TraceEntry"]["properties"]["tstate"]["type"] = "integer";

    // TTD (Time-Travel Debug) schemas — parent TDD §10.4.
    // Full Phase 2 surface: 10 endpoints across recording, seeking, stepping,
    // resume, and marker inspection. All time points use the TTDTimePoint
    // schema; responses that surface the session lifecycle state reuse the
    // state enum (idle|recording|detached).

    // Reusable time point — frame counter + intra-frame T-state offset.
    schemas["TTDTimePoint"]["type"] = "object";
    schemas["TTDTimePoint"]["description"] =
        "Lexicographic (frame, tInFrame) pair identifying a position in the "
        "recorded timeline. tInFrame is the T-state offset within the frame.";
    schemas["TTDTimePoint"]["properties"]["frame"]["type"] = "integer";
    schemas["TTDTimePoint"]["properties"]["frame"]["format"] = "uint64";
    schemas["TTDTimePoint"]["properties"]["tinframe"]["type"] = "integer";
    schemas["TTDTimePoint"]["properties"]["tinframe"]["format"] = "uint32";
    schemas["TTDCheck"]["type"] = "object";
    schemas["TTDCheck"]["description"] =
        "How exactly the position the machine was moved to came back (engine decision D7): the settings it was "
        "recorded with and the media it read, against this machine. In the reply of every verb that moves the "
        "machine through the history (seek, step-back, step-forward, step-instruction, reverse-step, "
        "reverse-continue) and in status while detached. not_bit_exact: the state is the recorded one, but a "
        "replay from it may differ (another configuration, a medium written since).";
    schemas["TTDCheck"]["properties"]["status"]["type"] = "string";
    for (const char* v : {"exact", "not_bit_exact", "degraded", "damaged"})
        schemas["TTDCheck"]["properties"]["status"]["enum"].append(v);
    schemas["TTDCheck"]["properties"]["message"]["type"] = "string";
    schemas["TTDCheck"]["properties"]["message"]["description"] = "Every issue in one sentence; empty when exact";
    schemas["TTDCheck"]["properties"]["issues"]["type"] = "array";
    schemas["TTDCheck"]["properties"]["issues"]["items"]["type"] = "object";
    schemas["TTDCheck"]["properties"]["issues"]["items"]["properties"]["kind"]["type"] = "string";
    for (const char* v : {"device_missing_state", "device_not_present", "layout_unsupported", "size_mismatch",
                          "device_set_differs", "firmware_differs", "configuration_differs", "data_damaged",
                          "after_restore_failed", "media_version_differs", "replay_diverged",
                          "picture_incomplete"})
        schemas["TTDCheck"]["properties"]["issues"]["items"]["properties"]["kind"]["enum"].append(v);
    schemas["TTDCheck"]["properties"]["issues"]["items"]["properties"]["severity"]["type"] = "string";
    schemas["TTDCheck"]["properties"]["issues"]["items"]["properties"]["device"]["type"] = "string";
    schemas["TTDCheck"]["properties"]["issues"]["items"]["properties"]["device"]["description"] =
        "The device instance; empty for a machine-wide issue (settings, media)";
    schemas["TTDCheck"]["properties"]["issues"]["items"]["properties"]["detail"]["type"] = "string";

    schemas["TTDStatusResponse"]["type"] = "object";
    schemas["TTDStatusResponse"]["properties"]["check"]["$ref"] = "#/components/schemas/TTDCheck";
    schemas["TTDStatusResponse"]["description"] =
        "Snapshot of the TTD recorder session for the requested emulator instance";
    schemas["TTDStatusResponse"]["properties"]["state"]["type"] = "string";
    schemas["TTDStatusResponse"]["properties"]["cards"]["type"] = "array";
    schemas["TTDStatusResponse"]["properties"]["cards"]["items"]["$ref"] = "#/components/schemas/TTDCardPosition";
    schemas["TTDStatusResponse"]["properties"]["cards"]["description"] =
        "Both CPUs: the main CPU's place is the position, each sound card CPU's here (as GET /ttd/position)";
    schemas["TTDStatusResponse"]["properties"]["state"]["enum"].append("idle");
    schemas["TTDStatusResponse"]["properties"]["state"]["enum"].append("recording");
    schemas["TTDStatusResponse"]["properties"]["state"]["enum"].append("detached");
    schemas["TTDStatusResponse"]["properties"]["state"]["description"] =
        "Session lifecycle state (parent TDD §4.2)";
    schemas["TTDStatusResponse"]["properties"]["session_start_frame"]["type"] = "integer";
    schemas["TTDStatusResponse"]["properties"]["session_start_frame"]["format"] = "uint64";
    schemas["TTDStatusResponse"]["properties"]["current_end_frame"]["type"] = "integer";
    schemas["TTDStatusResponse"]["properties"]["current_end_frame"]["format"] = "uint64";
    for (const char* name : {"history_limit_frames", "history_limit_bytes", "history_bytes", "evicted_checkpoints"})
    {
        schemas["TTDStatusResponse"]["properties"][name]["type"] = "integer";
        schemas["TTDStatusResponse"]["properties"][name]["format"] = "uint64";
    }
    schemas["TTDStatusResponse"]["properties"]["history_limit_frames"]["description"] =
        "History limit in checkpoints (frames); 0 = none (POST /ttd/history-limit)";
    schemas["TTDStatusResponse"]["properties"]["history_limit_bytes"]["description"] =
        "History limit in bytes of checkpoint data; 0 = none";
    schemas["TTDStatusResponse"]["properties"]["history_bytes"]["description"] =
        "Checkpoint data held now: page-store slots plus device blobs (what the byte limit bounds)";
    schemas["TTDStatusResponse"]["properties"]["evicted_checkpoints"]["description"] =
        "Oldest checkpoints released by the history limit in this session (no recording folder)";
    // Two tiers (P3): with a recording folder the limit moves segments to disk; a restore reads one back
    for (const char* name : {"evicted_to_disk_segments", "evicted_to_disk_checkpoints", "read_back_segments",
                             "read_back_bytes", "read_back_capacity", "read_back_loads", "read_back_hits",
                             "read_back_failures"})
    {
        schemas["TTDStatusResponse"]["properties"][name]["type"] = "integer";
        schemas["TTDStatusResponse"]["properties"][name]["format"] = "uint64";
    }
    schemas["TTDStatusResponse"]["properties"]["disk_tier_active"]["type"] = "boolean";
    schemas["TTDStatusResponse"]["properties"]["disk_tier_active"]["description"] =
        "The history limit evicts segments to the recording folder's files (nothing is released)";
    schemas["TTDStatusResponse"]["properties"]["evicted_to_disk_segments"]["description"] =
        "Segments held on disk only now (still seekable)";
    schemas["TTDStatusResponse"]["properties"]["evicted_to_disk_checkpoints"]["description"] =
        "Checkpoints of the segments on disk only";
    schemas["TTDStatusResponse"]["properties"]["read_back_segments"]["description"] =
        "The read-back cache: evicted segments in memory again for a restore";
    schemas["TTDStatusResponse"]["properties"]["read_back_bytes"]["description"] = "Payload bytes of the read-back cache";
    schemas["TTDStatusResponse"]["properties"]["read_back_capacity"]["description"] =
        "The read-back cache's capacity in segments (least recently used goes first)";
    schemas["TTDStatusResponse"]["properties"]["read_back_loads"]["description"] =
        "Segments read back from their files in this session";
    schemas["TTDStatusResponse"]["properties"]["read_back_hits"]["description"] =
        "Restores that moved to a segment the read-back cache already held (no file read)";
    schemas["TTDStatusResponse"]["properties"]["read_back_failures"]["description"] =
        "Read backs that failed (the restore reported the segment)";
    schemas["TTDStatusResponse"]["properties"]["checkpoint_count"]["type"] = "integer";
    schemas["TTDStatusResponse"]["properties"]["checkpoint_count"]["format"] = "uint64";
    schemas["TTDStatusResponse"]["properties"]["page_store_bytes"]["type"] = "integer";
    schemas["TTDStatusResponse"]["properties"]["page_store_bytes"]["format"] = "uint64";
    schemas["TTDStatusResponse"]["properties"]["page_store_bytes"]["description"] =
        "Capacity (allocated) of the COW page store — for budget checks";
    schemas["TTDStatusResponse"]["properties"]["page_store_used_bytes"]["type"] = "integer";
    schemas["TTDStatusResponse"]["properties"]["page_store_used_bytes"]["format"] = "uint64";
    schemas["TTDStatusResponse"]["properties"]["page_store_used_bytes"]["description"] =
        "Live slot bytes currently held by the COW page store";
    schemas["TTDStatusResponse"]["properties"]["baseline_frames_captured"]["type"] = "integer";
    schemas["TTDStatusResponse"]["properties"]["baseline_frames_captured"]["format"] = "uint64";
    schemas["TTDStatusResponse"]["properties"]["baseline_frames_captured"]["description"] =
            "Count of distinct 16 KB RAM page snapshots currently held in the "
            "COW page store (live slots). Grows when new pages are captured, "
            "shrinks when old pages are released via session invalidation or "
            "future thinning. Multiply by 16384 to compare against "
            "page_store_used_bytes.";
    // --- Provenance: recorded here, or opened from a file? -----------------
    schemas["TTDStatusResponse"]["properties"]["loaded_from_file"]["type"] = "boolean";
    schemas["TTDStatusResponse"]["properties"]["loaded_from_file"]["description"] =
            "True when the timeline came from a .ttd file rather than from live "
            "capture in this process. A loaded session and a live one are "
            "otherwise indistinguishable from the counters below.";
    schemas["TTDStatusResponse"]["properties"]["source_path"]["type"] = "string";
    schemas["TTDStatusResponse"]["properties"]["source_path"]["description"] =
            "Path the session was loaded from. Empty for live recordings.";
    schemas["TTDStatusResponse"]["properties"]["captured_at_unix_ms"]["type"] = "integer";
    schemas["TTDStatusResponse"]["properties"]["captured_at_unix_ms"]["format"] = "uint64";
    schemas["TTDStatusResponse"]["properties"]["captured_at_unix_ms"]["description"] =
            "Wall-clock capture time recorded in the file (ms since Unix epoch). "
            "Zero for a live recording, which has not been written anywhere yet.";

    // --- Machine -----------------------------------------------------------
    schemas["TTDStatusResponse"]["properties"]["model_id"]["type"] = "integer";
    schemas["TTDStatusResponse"]["properties"]["model_id"]["description"] =
            "eModel value the session belongs to. A session refuses to load into "
            "a different model.";
    schemas["TTDStatusResponse"]["properties"]["machine"]["$ref"] = "#/components/schemas/TTDRecordedMachine";
    schemas["TTDStatusResponse"]["properties"]["machine"]["nullable"] = true;
    schemas["TTDStatusResponse"]["properties"]["machine"]["description"] =
            "The machine the session was recorded on (null while there is no session)";
    schemas["TTDStatusResponse"]["properties"]["recorded_by"]["type"] = "string";
    schemas["TTDStatusResponse"]["properties"]["recorded_by"]["nullable"] = true;
    schemas["TTDStatusResponse"]["properties"]["recorded_by"]["description"] =
            "Symbolic id of the instance that recorded a loaded file (null for a live recording)";
    schemas["TTDStatusResponse"]["properties"]["model_ram_pages"]["type"] = "integer";
    schemas["TTDStatusResponse"]["properties"]["model_ram_pages"]["description"] =
            "Exclusive RAM page-index bound for the model. A BOUND, not a page "
            "count: a 48K machine reports 6 because its three pages are numbered "
            "0, 2 and 5.";

    // --- Sections ----------------------------------------------------------
    schemas["TTDStatusResponse"]["properties"]["write_journal_records"]["type"] = "integer";
    schemas["TTDStatusResponse"]["properties"]["write_journal_records"]["format"] = "uint64";
    schemas["TTDStatusResponse"]["properties"]["write_journal_records"]["description"] =
            "Memory/port write records currently held in the ring. Normally the "
            "largest part of a session.";
    schemas["TTDStatusResponse"]["properties"]["write_journal_bytes"]["type"] = "integer";
    schemas["TTDStatusResponse"]["properties"]["write_journal_bytes"]["format"] = "uint64";
    schemas["TTDStatusResponse"]["properties"]["write_journal_bytes"]["description"] =
            "In-memory footprint of those records (12 bytes each). The on-disk "
            "section is block-compressed and much smaller.";
    schemas["TTDStatusResponse"]["properties"]["coverage_index_frames"]["type"] = "integer";
    schemas["TTDStatusResponse"]["properties"]["coverage_index_frames"]["format"] = "uint64";
    schemas["TTDStatusResponse"]["properties"]["coverage_index_frames"]["description"] =
            "Frames covered by the reverse-search index. Zero means reverse "
            "queries fall back to replaying frames — correct, but orders of "
            "magnitude slower.";
    schemas["TTDStatusResponse"]["properties"]["coverage_index_bytes"]["type"] = "integer";
    schemas["TTDStatusResponse"]["properties"]["coverage_index_bytes"]["format"] = "uint64";
    schemas["TTDStatusResponse"]["properties"]["coverage_index_bytes"]["description"] =
            "Compressed size of the coverage index across all access kinds.";
    schemas["TTDStatusResponse"]["properties"]["bookmark_count"]["type"] = "integer";
    schemas["TTDStatusResponse"]["properties"]["bookmark_count"]["format"] = "uint64";
    schemas["TTDStatusResponse"]["properties"]["bookmark_count"]["description"] =
            "Agent bookmarks currently stored beside the timeline (TD-4). "
            "Advisory annotations — unlike external-event markers they never "
            "halt a seek.";

    // TTD branches: present only when the session has branches
    schemas["TTDStatusResponse"]["properties"]["branch"]["$ref"] = "#/components/schemas/TTDBranchRef";
    schemas["TTDStatusResponse"]["properties"]["branch"]["description"] =
        "Only with branches: the active branch (recording continues on it).";
    schemas["TTDStatusResponse"]["properties"]["viewed_branch"]["$ref"] = "#/components/schemas/TTDBranchRef";
    schemas["TTDStatusResponse"]["properties"]["viewed_branch"]["description"] =
        "Only with branches: the branch the current moment belongs to (on the active lineage).";
    schemas["TTDStatusResponse"]["properties"]["branch_count"]["type"] = "integer";
    schemas["TTDStatusResponse"]["properties"]["branch_count"]["description"] =
        "Only with branches: how many there are, the trunk included (GET /ttd/branches lists them).";

    schemas["TTDStatusResponse"]["properties"]["input_event_count"]["type"] = "integer";
    schemas["TTDStatusResponse"]["properties"]["input_event_count"]["format"] = "uint64";
    schemas["TTDStatusResponse"]["properties"]["input_event_count"]["description"] =
            "Input events of the session (keyboard, Kempston Mouse, General Sound "
            "host stimuli) that replay applies at their recorded times. Saved in "
            "the .ttd file.";
    schemas["TTDStatusResponse"]["properties"]["external_event_count"]["type"] = "integer";
    schemas["TTDStatusResponse"]["properties"]["external_event_count"]["format"] = "uint64";
    schemas["TTDStatusResponse"]["properties"]["external_event_count"]["description"] =
            "External-event markers (tape control, disk and media writes, debugger "
            "edits, resets): replay barriers a seek stops at. Saved in the .ttd file.";
    schemas["TTDStatusResponse"]["properties"]["input_history_complete"]["type"] = "boolean";
    schemas["TTDStatusResponse"]["properties"]["input_history_complete"]["description"] =
            "False only for a session loaded from a file written before input and "
            "external events were saved: replay inside a frame runs without the "
            "recorded input and may differ from the recording. Checkpoint restores "
            "stay exact.";
    schemas["TTDStatusResponse"]["properties"]["port_journal_active"]["type"] = "boolean";
    schemas["TTDStatusResponse"]["properties"]["port_journal_active"]["description"] =
            "True when the session holds every IN result of its history (port-read "
            "journal): replay feeds the CPU the recorded values and needs no media "
            "file or host device. False on configurations the first version does not "
            "isolate (TSConf, ZX Next, NeoGS) and for files without the journal.";
    schemas["TTDStatusResponse"]["properties"]["port_journal_off_reason"]["type"] = "string";
    schemas["TTDStatusResponse"]["properties"]["port_journal_off_reason"]["nullable"] = true;
    schemas["TTDStatusResponse"]["properties"]["port_journal_off_reason"]["description"] =
            "Why the port-read journal is off for this session; null while it is active "
            "or no session exists.";
    schemas["TTDStatusResponse"]["properties"]["port_read_count"]["type"] = "integer";
    schemas["TTDStatusResponse"]["properties"]["port_read_count"]["format"] = "uint64";
    schemas["TTDStatusResponse"]["properties"]["port_read_count"]["description"] =
            "IN results recorded in the port-read journal.";
    schemas["TTDStatusResponse"]["properties"]["port_journal_bytes"]["type"] = "integer";
    schemas["TTDStatusResponse"]["properties"]["port_journal_bytes"]["format"] = "uint64";
    schemas["TTDStatusResponse"]["properties"]["port_journal_bytes"]["description"] =
            "Size of both port journals (IN and OUT) in a .ttd file (compressed).";
    schemas["TTDStatusResponse"]["properties"]["port_replay_value_mismatches"]["type"] = "integer";
    schemas["TTDStatusResponse"]["properties"]["port_replay_value_mismatches"]["format"] = "uint64";
    schemas["TTDStatusResponse"]["properties"]["port_replay_value_mismatches"]["description"] =
            "Replayed reads whose live device answer differed from the recording (a "
            "changed or missing medium, a host device); the CPU got the recorded value.";
    schemas["TTDStatusResponse"]["properties"]["port_replay_divergences"]["type"] = "integer";
    schemas["TTDStatusResponse"]["properties"]["port_replay_divergences"]["format"] = "uint64";
    schemas["TTDStatusResponse"]["properties"]["port_replay_divergences"]["description"] =
            "Replayed INs and OUTs at another time, from another instruction or to "
            "another port, and OUTs of another value: execution itself left the "
            "recording. Expected to stay 0.";
    schemas["TTDStatusResponse"]["properties"]["port_write_count"]["type"] = "integer";
    schemas["TTDStatusResponse"]["properties"]["port_write_count"]["format"] = "uint64";
    schemas["TTDStatusResponse"]["properties"]["port_write_count"]["description"] =
            "OUTs recorded in the port-write journal.";

    schemas["TTDStatusResponse"]["properties"]["last_drop_reason"]["type"] = "string";
    schemas["TTDStatusResponse"]["properties"]["last_drop_reason"]["nullable"] = true;
    schemas["TTDStatusResponse"]["properties"]["last_drop_reason"]["description"] =
            "What dropped the last history (e.g. snapshot-load, disk-load, rom-reload, an invalidate reason, "
            "ZX-Evo SD card activity); null until a history is dropped";

    schemas["TTDStatusResponse"]["properties"]["last_stop_reason"]["type"] = "string";
    schemas["TTDStatusResponse"]["properties"]["last_stop_reason"]["nullable"] = true;
    schemas["TTDStatusResponse"]["properties"]["last_stop_reason"]["description"] =
            "What stopped the last recording when no stop request did: feature-off:timetravel or "
            "feature-off:debugmode (FR-17, a clean stop; the history is kept), or capture-failed (the history's store "
            "did not take a frame; everything before it is kept), or disk-full (under 128 MB free for the recording's "
            "files; they are finished whole). Null otherwise; cleared by a new recording";

    schemas["TTDStatusResponse"]["properties"]["unavailable_reason"]["type"] = "string";
    schemas["TTDStatusResponse"]["properties"]["unavailable_reason"]["nullable"] = true;
    schemas["TTDStatusResponse"]["properties"]["unavailable_reason"]["description"] =
            "Why time travel is not available for this machine at all (e.g. a ZX-Poly member: its four "
            "modules need one shared timeline); /ttd/start answers 409 with it. null when available";

    schemas["TTDStatusResponse"]["properties"]["session_heap_bytes"]["type"] = "integer";
    schemas["TTDStatusResponse"]["properties"]["session_heap_bytes"]["format"] = "uint64";
    schemas["TTDStatusResponse"]["properties"]["session_heap_bytes"]["description"] =
            "Real heap footprint of the recorded session in bytes. Sums every "
            "allocation the session owns: page store (slot table and every "
            "compressed page payload), per-checkpoint metadata (CPU/chipset "
            "snapshot + page-ref vector + peripheral blobs), input journal, "
            "external-event journal, dirty-page scratch, the write journal's "
            "committed ring chunks, the coverage index and the decoded-frame "
            "cache. This is the number to display "
            "for 'session size' — distinct from page_store_bytes (just the "
            "page-store vector) and page_store_used_bytes (live slots only, "
            "always ~100% of capacity because the COW store auto-grows).";
    schemas["TTDStatusResponse"]["properties"]["ttd_available"]["type"] = "boolean";
    schemas["TTDStatusResponse"]["properties"]["ttd_available"]["description"] =
        "False when the manager is missing (minimal build); state will be \"idle\"";
    schemas["TTDStatusResponse"]["properties"]["recording_paused"]["type"] = "boolean";
    schemas["TTDStatusResponse"]["properties"]["recording_paused"]["description"] =
        "D8: a seek, step or reverse query while recording paused the recording; state is detached. "
        "Resuming at its end (resume, or running into it) continues the same recording; stop ends it";
    schemas["TTDStatusResponse"]["properties"]["start_pending"]["type"] = "boolean";
    schemas["TTDStatusResponse"]["properties"]["start_pending"]["description"] =
        "A start was asked while the machine stood inside the sound card's run (a General Sound breakpoint): the "
        "recording begins at the next frame boundary; state stays idle until then, stop cancels it";
    schemas["TTDStatusResponse"]["properties"]["earliest"]["$ref"] = "#/components/schemas/TTDTimePoint";
    schemas["TTDStatusResponse"]["properties"]["earliest"]["description"] =
        "The earliest position the history keeps (D12): where 'jump to start' goes. Older frames were "
        "released by the history limit or never recorded. null when there is no history";
    schemas["TTDStatusResponse"]["properties"]["black_box"]["type"] = "boolean";
    schemas["TTDStatusResponse"]["properties"]["black_box"]["description"] =
        "The black box is armed on this instance (started with black_box, or by unreal-qt's "
        "Debug > Time Travel > Always Record): its recordings keep the last minutes and step aside for turbo and "
        "host speed";
    schemas["TTDStatusResponse"]["properties"]["recording_folder"]["type"] = "string";
    schemas["TTDStatusResponse"]["properties"]["recording_folder"]["nullable"] = true;
    schemas["TTDStatusResponse"]["properties"]["recording_folder"]["description"] =
        "The folder the current session's segment files are written to as it records "
        "(~/.unreal-ng/ttd/<date-time>-<name>/, the engine in unreal-qt and the automation app); null when none. "
        "Deleted with its session (a new session, invalidate, closing the instance); kept after a crash and when "
        "a black box restarts after an acceleration or a machine change (load it with /ttd/load), removed by the "
        "startup cleanup 7 days after its process ended";
    schemas["TTDStatusResponse"]["properties"]["backend"]["type"] = "string";
    schemas["TTDStatusResponse"]["properties"]["backend"]["description"] =
        "Which implementation records on this instance: \"engine\"; null when time travel is not available";
    // The write journal (D40): the same fields in /ttd/status, /ttd/journal and the build response
    {
        Json::Value journal;
        journal["write_journal_enabled"]["type"] = "boolean";
        journal["write_journal_enabled"]["description"] =
            "The write journal is recorded now (while recording) or will be at the next start. Off by default; "
            "switched with POST /ttd/journal or `journal` on /ttd/start";
        journal["write_journal_complete"]["type"] = "boolean";
        journal["write_journal_complete"]["description"] =
            "One span covers the whole session: every write search answers from the journal";
        journal["write_journal_segments"]["type"] = "array";
        journal["write_journal_segments"]["description"] =
            "The spans the journal covers, oldest first: from (excluded) to (included), as frame and T-state. "
            "Write searches inside them answer at once; outside they replay one frame (same answer)";
        Json::Value& span = journal["write_journal_segments"]["items"];
        span["type"] = "object";
        for (const char* field : {"from_frame", "from_tinframe", "to_frame", "to_tinframe"})
            span["properties"][field]["type"] = "integer";
        journal["write_journal_build"]["type"] = "object";
        journal["write_journal_build"]["description"] =
            "A build by replay (POST /ttd/journal/build): active, frames done, frames to build";
        journal["write_journal_build"]["properties"]["active"]["type"] = "boolean";
        journal["write_journal_build"]["properties"]["done"]["type"] = "integer";
        journal["write_journal_build"]["properties"]["total"]["type"] = "integer";
        for (const std::string& name : journal.getMemberNames())
            schemas["TTDStatusResponse"]["properties"][name] = journal[name];

        schemas["TTDJournalResponse"]["type"] = "object";
        schemas["TTDJournalResponse"]["description"] = "GET / POST /ttd/journal: the write journal's state";
        for (const std::string& name : journal.getMemberNames())
            schemas["TTDJournalResponse"]["properties"][name] = journal[name];
        schemas["TTDJournalResponse"]["properties"]["write_journal_records"]["type"] = "integer";
        schemas["TTDJournalResponse"]["properties"]["write_journal_setting"]["type"] = "boolean";
        schemas["TTDJournalResponse"]["properties"]["write_journal_setting"]["description"] =
            "The choice for recordings, also without a session (write_journal_enabled: a journal is recorded now)";

        schemas["TTDJournalBuildResponse"]["type"] = "object";
        schemas["TTDJournalBuildResponse"]["description"] = "POST /ttd/journal/build: what was built, and the journal now";
        for (const std::string& name : journal.getMemberNames())
            schemas["TTDJournalBuildResponse"]["properties"][name] = journal[name];
        Json::Value& b = schemas["TTDJournalBuildResponse"]["properties"];
        b["ok"]["type"] = "boolean";
        b["error"]["type"] = "string";
        b["error"]["description"] = "Why the build was refused (ok false)";
        b["cancelled"]["type"] = "boolean";
        b["frames_built"]["type"] = "integer";
        b["frames_covered"]["type"] = "integer";
        b["frames_covered"]["description"] = "Already inside a span, left as they were";
        b["frames_refused"]["type"] = "integer";
        b["frames_refused"]["description"] = "Hold a barrier (a marker without the data a replay needs): cannot be replayed";
        b["records"]["type"] = "integer";
        b["records"]["description"] = "Writes added";
    }

    // ---------------------------------------------------------------------
    // POST /ttd/start response
    // ---------------------------------------------------------------------
    schemas["TTDStartResponse"]["type"] = "object";
    schemas["TTDStartResponse"]["description"] =
        "Response from POST /ttd/start. started=false when already recording; "
        "already_active=true if recording was in progress before the call.";
    schemas["TTDStartResponse"]["properties"]["started"]["type"] = "boolean";
    schemas["TTDStartResponse"]["properties"]["already_active"]["type"] = "boolean";
    schemas["TTDStartResponse"]["properties"]["state"]["type"] = "string";
    schemas["TTDStartResponse"]["properties"]["black_box"]["type"] = "boolean";
    schemas["TTDStartResponse"]["properties"]["start_pending"]["type"] = "boolean";
    schemas["TTDStartResponse"]["properties"]["start_pending"]["description"] =
        "Started inside the sound card's run (a General Sound breakpoint): the recording begins at the next frame "
        "boundary, state idle until then";
    schemas["TTDStartResponse"]["properties"]["state"]["enum"].append("idle");
    schemas["TTDStartResponse"]["properties"]["state"]["enum"].append("recording");
    schemas["TTDStartResponse"]["properties"]["state"]["enum"].append("detached");
    schemas["TTDStartResponse"]["properties"]["history_limit_frames"]["type"] = "integer";
    schemas["TTDStartResponse"]["properties"]["history_limit_bytes"]["type"] = "integer";
    schemas["TTDStartResponse"]["properties"]["history_limit_frames"]["description"] =
        "History limit in force (frames, 0 = none); see POST /ttd/history-limit";
    schemas["TTDStartResponse"]["properties"]["history_limit_bytes"]["description"] = "History limit in force (bytes, 0 = none)";
    schemas["TTDStartResponse"]["properties"]["write_journal_enabled"]["type"] = "boolean";
    schemas["TTDStartResponse"]["properties"]["write_journal_enabled"]["description"] =
        "Whether the write journal is recorded (the `journal` option; off by default)";

    // ---------------------------------------------------------------------
    // POST /ttd/stop response
    // ---------------------------------------------------------------------
    schemas["TTDStopResponse"]["type"] = "object";
    schemas["TTDStopResponse"]["description"] =
        "Response from POST /ttd/stop. stopped=false if recording was not "
        "active; the session still transitions to detached when history exists.";
    schemas["TTDStopResponse"]["properties"]["stopped"]["type"] = "boolean";
    schemas["TTDStopResponse"]["properties"]["state"]["type"] = "string";
    schemas["TTDStopResponse"]["properties"]["state"]["enum"].append("idle");
    schemas["TTDStopResponse"]["properties"]["state"]["enum"].append("recording");
    schemas["TTDStopResponse"]["properties"]["state"]["enum"].append("detached");

    // ---------------------------------------------------------------------
    // POST /ttd/invalidate request + response
    // ---------------------------------------------------------------------
    schemas["TTDInvalidateRequest"]["type"] = "object";
    schemas["TTDInvalidateRequest"]["description"] =
        "Optional request body for POST /ttd/invalidate. Carries a "
        "human-readable reason that is logged and surfaced in subsequent "
        "status queries. Entirely optional — defaults to "
        "\"WebAPI invalidate\".";
    schemas["TTDInvalidateRequest"]["properties"]["reason"]["type"] = "string";

    schemas["TTDInvalidateResponse"]["type"] = "object";
    schemas["TTDInvalidateResponse"]["description"] =
        "Response from POST /ttd/invalidate. invalidated is always true on "
        "200; the session returns to state=\"idle\".";
    schemas["TTDInvalidateResponse"]["properties"]["invalidated"]["type"] = "boolean";
    schemas["TTDInvalidateResponse"]["properties"]["reason"]["type"] = "string";
    schemas["TTDInvalidateResponse"]["properties"]["state"]["type"] = "string";
    schemas["TTDInvalidateResponse"]["properties"]["state"]["enum"].append("idle");
    schemas["TTDInvalidateResponse"]["properties"]["state"]["enum"].append("recording");
    schemas["TTDInvalidateResponse"]["properties"]["state"]["enum"].append("detached");

    // ---------------------------------------------------------------------
    // POST /ttd/seek request + response
    // ---------------------------------------------------------------------
    schemas["TTDSeekRequest"]["type"] = "object";
    schemas["TTDSeekRequest"]["description"] =
        "Request body for POST /ttd/seek. Either frame (with optional tinframe) "
        "or bookmark must be present — a bookmark label resolves to its stored "
        "(frame, tinframe) first. A frame without tinframe is the frame's end "
        "(D13: state and picture of {frame+1, 0}; arrived_at names it "
        "{frame, its length}); tinframe 0 is the frame's start.";
    schemas["TTDSeekRequest"]["properties"]["frame"]["type"] = "integer";
    schemas["TTDSeekRequest"]["properties"]["frame"]["format"] = "uint64";
    schemas["TTDSeekRequest"]["properties"]["tinframe"]["type"] = "integer";
    schemas["TTDSeekRequest"]["properties"]["tinframe"]["format"] = "uint32";
    schemas["TTDSeekRequest"]["properties"]["bookmark"]["type"] = "string";
    schemas["TTDSeekRequest"]["properties"]["bookmark"]["description"] =
            "TD-4 bookmark label to seek to (alternative to frame). Unknown "
            "labels get a 404.";
    schemas["TTDSeekRequest"]["properties"]["cpu"]["type"] = "string";
    schemas["TTDSeekRequest"]["properties"]["cpu"]["enum"].append("main");
    schemas["TTDSeekRequest"]["properties"]["cpu"]["enum"].append("gs");
    schemas["TTDSeekRequest"]["properties"]["cpu"]["enum"].append("neogs");
    schemas["TTDSeekRequest"]["properties"]["cpu"]["enum"].append("ms");
    schemas["TTDSeekRequest"]["properties"]["cpu"]["enum"].append("multisound");
    schemas["TTDSeekRequest"]["properties"]["cpu"]["description"] =
        "A sound card's CPU (gs-debugger design §8): the move is on its instructions, the main CPU follows by "
        "replay; the reply is a TTDCardMoveResponse. With it only instruction is taken.";
    schemas["TTDSeekRequest"]["properties"]["instruction"]["type"] = "integer";
    schemas["TTDSeekRequest"]["properties"]["instruction"]["format"] = "uint64";
    schemas["TTDSeekRequest"]["properties"]["instruction"]["description"] =
        "With cpu: the card CPU's instruction count to stand at (TTDCardPosition.instruction)";

    schemas["TTDSeekResponse"]["type"] = "object";
    schemas["TTDSeekResponse"]["properties"]["check"]["$ref"] = "#/components/schemas/TTDCheck";
    schemas["TTDSeekResponse"]["description"] =
        "Response from POST /ttd/seek. reached=true only when the engine "
        "arrived at the requested target. halt_reason explains why the "
        "engine halted where it did: target (success), external_event "
        "(stopped at a replay barrier — see blocking_marker), out_of_range "
        "(target lies outside the recorded timeline).";
    schemas["TTDSeekResponse"]["properties"]["reached"]["type"] = "boolean";
    schemas["TTDSeekResponse"]["properties"]["arrived_at"]["$ref"] =
        "#/components/schemas/TTDTimePoint";
    schemas["TTDSeekResponse"]["properties"]["halt_reason"]["type"] = "string";
    schemas["TTDSeekResponse"]["properties"]["halt_reason"]["enum"].append("target");
    schemas["TTDSeekResponse"]["properties"]["halt_reason"]["enum"].append("external_event");
    schemas["TTDSeekResponse"]["properties"]["halt_reason"]["enum"].append("out_of_range");
    schemas["TTDSeekResponse"]["properties"]["earliest"]["$ref"] = "#/components/schemas/TTDTimePoint";
    schemas["TTDSeekResponse"]["properties"]["earliest"]["description"] =
        "Present when the target lies before the earliest position kept (halt_reason out_of_range, D12; "
        "the engine): that position, with message naming it. The machine has not moved";
    schemas["TTDSeekResponse"]["properties"]["blocking_marker"]["$ref"] =
        "#/components/schemas/TTDMarker";
    schemas["TTDSeekResponse"]["properties"]["blocking_marker"]["description"] =
        "Present only when halt_reason == external_event";
    schemas["TTDSeekResponse"]["properties"]["state"]["type"] = "string";
    schemas["TTDSeekResponse"]["properties"]["state"]["enum"].append("idle");
    schemas["TTDSeekResponse"]["properties"]["state"]["enum"].append("recording");
    schemas["TTDSeekResponse"]["properties"]["state"]["enum"].append("detached");
    schemas["TTDSeekResponse"]["properties"]["bookmark"]["type"] = "string";
    schemas["TTDSeekResponse"]["properties"]["bookmark"]["description"] =
            "Present only when the seek was requested by bookmark label (TD-4). "
            "Echoes the resolved label.";

    // ---------------------------------------------------------------------
    // Reusable marker — external event that acts as a replay barrier.
    // Surfaced in TTDSeekResponse.blocking_marker and TTDMarkersResponse.
    // ---------------------------------------------------------------------
    schemas["TTDMarker"]["type"] = "object";
    schemas["TTDMarker"]["description"] =
        "External-event marker (replay barrier). Per ttd::TTDExternalEventKind "
        "the kind is one of: tape_control, disk_write, debugger_edit, "
        "hardware_reset, other. debugger_edit is written only while recording, when a tool edits the "
        "machine (CLI/WebAPI memory writes, WebAPI page writes, Lua/Python memory, page and assembler "
        "writes, DeZog edits). hardware_reset is reserved and never written: a reset stops the recording "
        "instead.";
    schemas["TTDMarker"]["properties"]["frame"]["type"] = "integer";
    schemas["TTDMarker"]["properties"]["frame"]["format"] = "uint64";
    schemas["TTDMarker"]["properties"]["tinframe"]["type"] = "integer";
    schemas["TTDMarker"]["properties"]["tinframe"]["format"] = "uint32";
    schemas["TTDMarker"]["properties"]["kind"]["type"] = "string";
    schemas["TTDMarker"]["properties"]["kind"]["enum"].append("tape_control");
    schemas["TTDMarker"]["properties"]["kind"]["enum"].append("disk_write");
    schemas["TTDMarker"]["properties"]["kind"]["enum"].append("debugger_edit");
    schemas["TTDMarker"]["properties"]["kind"]["enum"].append("hardware_reset");
    schemas["TTDMarker"]["properties"]["kind"]["enum"].append("other");
    schemas["TTDMarker"]["properties"]["reason"]["type"] = "string";

    // ---------------------------------------------------------------------
    // POST /ttd/step-back and /ttd/step-forward share this response.
    // ---------------------------------------------------------------------
    schemas["TTDStepResponse"]["type"] = "object";
    schemas["TTDStepResponse"]["properties"]["check"]["$ref"] = "#/components/schemas/TTDCheck";
    schemas["TTDStepResponse"]["description"] =
        "Response from POST /ttd/step-back and /ttd/step-forward. stepped=false "
        "when the step would move outside the recorded timeline; frame and "
        "tinframe always reflect the current position after the attempt.";
    schemas["TTDStepResponse"]["properties"]["stepped"]["type"] = "boolean";
    schemas["TTDStepResponse"]["properties"]["frame"]["type"] = "integer";
    schemas["TTDStepResponse"]["properties"]["frame"]["format"] = "uint64";
    schemas["TTDStepResponse"]["properties"]["tinframe"]["type"] = "integer";
    schemas["TTDStepResponse"]["properties"]["tinframe"]["format"] = "uint32";

    // ---------------------------------------------------------------------
    // POST /ttd/resume request + response
    // ---------------------------------------------------------------------
    schemas["TTDResumeRequest"]["type"] = "object";
    schemas["TTDResumeRequest"]["description"] =
        "Optional request body for POST /ttd/resume. Omit to resume from "
        "the current position; include frame (and optionally tinframe) to "
        "resume from a specific time point.";
    schemas["TTDResumeRequest"]["properties"]["frame"]["type"] = "integer";
    schemas["TTDResumeRequest"]["properties"]["frame"]["format"] = "uint64";
    schemas["TTDResumeRequest"]["properties"]["tinframe"]["type"] = "integer";
    schemas["TTDResumeRequest"]["properties"]["tinframe"]["format"] = "uint32";
    schemas["TTDResumeRequest"]["properties"]["media"]["type"] = "string";
    schemas["TTDResumeRequest"]["properties"]["media"]["enum"].append("empty");
    schemas["TTDResumeRequest"]["properties"]["media"]["enum"].append("keep");
    schemas["TTDResumeRequest"]["properties"]["media"]["enum"].append("ask");
    schemas["TTDResumeRequest"]["properties"]["media"]["description"] =
        "A medium that cannot go back to the resume point (another medium in the slot, a write beyond its undo "
        "log): empty (default) takes it out of its slot, keep leaves it as it is, ask resumes nothing and answers "
        "needs_decision with the slots. A medium is never set back onto content it is not proven to be.";

    schemas["TTDResumeResponse"]["type"] = "object";
    schemas["TTDResumeResponse"]["description"] =
        "Response from POST /ttd/resume. resumed=true on success. frame "
        "and tinframe echo the effective resume point.";
    schemas["TTDResumeResponse"]["properties"]["resumed"]["type"] = "boolean";
    schemas["TTDResumeResponse"]["properties"]["frame"]["type"] = "integer";
    schemas["TTDResumeResponse"]["properties"]["frame"]["format"] = "uint64";
    schemas["TTDResumeResponse"]["properties"]["tinframe"]["type"] = "integer";
    schemas["TTDResumeResponse"]["properties"]["tinframe"]["format"] = "uint32";
    schemas["TTDResumeResponse"]["properties"]["needs_decision"]["type"] = "boolean";
    schemas["TTDResumeResponse"]["properties"]["needs_decision"]["description"] =
        "media=ask and some media cannot go back: nothing resumed, media lists them";
    schemas["TTDResumeResponse"]["properties"]["media"]["type"] = "array";
    schemas["TTDResumeResponse"]["properties"]["media"]["description"] =
        "The media that cannot go back to the resume point: slot, reason, and the decision taken (empty, keep, "
        "or kept with error when an empty slot was refused, e.g. a medium with unsaved writes)";
    schemas["TTDResumeResponse"]["properties"]["media"]["items"]["type"] = "object";
    for (const char* field : {"slot", "reason", "decision", "error"})
        schemas["TTDResumeResponse"]["properties"]["media"]["items"]["properties"][field]["type"] = "string";
    schemas["TTDResumeResponse"]["properties"]["state"]["type"] = "string";
    schemas["TTDResumeResponse"]["properties"]["state"]["enum"].append("idle");
    schemas["TTDResumeResponse"]["properties"]["state"]["enum"].append("recording");
    schemas["TTDResumeResponse"]["properties"]["state"]["enum"].append("detached");

    // ---------------------------------------------------------------------
    // GET /ttd/position response
    // ---------------------------------------------------------------------
    schemas["TTDPositionResponse"]["type"] = "object";
    schemas["TTDPositionResponse"]["description"] =
        "Response from GET /ttd/position. current is where the engine is "
        "now; session_end is the maximum reachable point in the timeline.";
    schemas["TTDPositionResponse"]["properties"]["current"]["$ref"] =
        "#/components/schemas/TTDTimePoint";
    schemas["TTDPositionResponse"]["properties"]["session_end"]["$ref"] =
        "#/components/schemas/TTDTimePoint";
    schemas["TTDPositionResponse"]["properties"]["state"]["type"] = "string";
    schemas["TTDPositionResponse"]["properties"]["state"]["enum"].append("idle");
    schemas["TTDPositionResponse"]["properties"]["state"]["enum"].append("recording");
    schemas["TTDPositionResponse"]["properties"]["state"]["enum"].append("detached");
    schemas["TTDPositionResponse"]["properties"]["cards"]["type"] = "array";
    schemas["TTDPositionResponse"]["properties"]["cards"]["items"]["$ref"] = "#/components/schemas/TTDCardPosition";
    schemas["TTDPositionResponse"]["properties"]["cards"]["description"] =
        "Each sound card CPU's readout as the last move left it (empty: no card with a CPU)";

    // ---------------------------------------------------------------------
    // Card positions (gs-debugger design §8)
    // ---------------------------------------------------------------------
    schemas["TTDCardPosition"]["type"] = "object";
    schemas["TTDCardPosition"]["description"] =
        "A sound card CPU's place. card_position: the machine stands at a card instruction (a card move put it "
        "there); the main CPU is then at its last completed instruction (main.frame / main.tinframe, main.pc) and "
        "main.t_offset T-states into the next (inside: > 0). Otherwise the card's count and PC are where it last ran.";
    schemas["TTDCardPosition"]["properties"]["cpu"]["type"] = "string";
    schemas["TTDCardPosition"]["properties"]["known"]["type"] = "boolean";
    schemas["TTDCardPosition"]["properties"]["known"]["description"] =
        "The card has an instruction count (false: a recording made before them is loaded)";
    schemas["TTDCardPosition"]["properties"]["instruction"]["type"] = "integer";
    schemas["TTDCardPosition"]["properties"]["instruction"]["format"] = "uint64";
    schemas["TTDCardPosition"]["properties"]["instruction"]["nullable"] = true;
    schemas["TTDCardPosition"]["properties"]["pc"]["type"] = "integer";
    schemas["TTDCardPosition"]["properties"]["card_position"]["type"] = "boolean";
    schemas["TTDCardPosition"]["properties"]["caught_up"]["type"] = "boolean";
    schemas["TTDCardPosition"]["properties"]["main"]["type"] = "object";
    schemas["TTDCardPosition"]["properties"]["main"]["properties"]["frame"]["type"] = "integer";
    schemas["TTDCardPosition"]["properties"]["main"]["properties"]["tinframe"]["type"] = "integer";
    schemas["TTDCardPosition"]["properties"]["main"]["properties"]["pc"]["type"] = "integer";
    schemas["TTDCardPosition"]["properties"]["main"]["properties"]["t_offset"]["type"] = "integer";
    schemas["TTDCardPosition"]["properties"]["main"]["properties"]["inside"]["type"] = "boolean";

    schemas["TTDCardMoveResponse"]["type"] = "object";
    schemas["TTDCardMoveResponse"]["description"] =
        "Response of seek / step-instruction (kind in, over, out or to) / reverse-step / reverse-step-over / "
        "reverse-continue with cpu naming a card. reached false "
        "with status at_start, at_end or no_hit is an answer (HTTP 200: nothing moved); no_card, no_count, "
        "no_history and no_breakpoints are refused (409), failed is 500.";
    schemas["TTDCardMoveResponse"]["properties"]["cpu"]["type"] = "string";
    schemas["TTDCardMoveResponse"]["properties"]["status"]["type"] = "string";
    for (const char* status : {"ok", "no_card", "no_count", "no_history", "at_start", "at_end", "no_breakpoints",
                               "no_hit", "failed"})
        schemas["TTDCardMoveResponse"]["properties"]["status"]["enum"].append(status);
    schemas["TTDCardMoveResponse"]["properties"]["reached"]["type"] = "boolean";
    schemas["TTDCardMoveResponse"]["properties"]["from"]["type"] = "integer";
    schemas["TTDCardMoveResponse"]["properties"]["from"]["description"] = "The card's instruction count before the move";
    schemas["TTDCardMoveResponse"]["properties"]["target"]["type"] = "integer";
    schemas["TTDCardMoveResponse"]["properties"]["target"]["description"] = "The instruction count moved to";
    schemas["TTDCardMoveResponse"]["properties"]["message"]["type"] = "string";
    schemas["TTDCardMoveResponse"]["properties"]["card"]["$ref"] = "#/components/schemas/TTDCardPosition";
    schemas["TTDCardMoveResponse"]["properties"]["searched_frames"]["type"] = "integer";
    schemas["TTDCardMoveResponse"]["properties"]["truncated"]["type"] = "boolean";
    schemas["TTDCardMoveResponse"]["properties"]["breakpoint"]["type"] = "object";
    schemas["TTDCardMoveResponse"]["properties"]["breakpoint"]["description"] =
        "reverse-continue: the card breakpoint hit (id, kind, address); step-instruction kind over / out: the card "
        "breakpoint that ended the step";
    schemas["TTDCardMoveResponse"]["properties"]["kind"]["type"] = "string";
    schemas["TTDCardMoveResponse"]["properties"]["kind"]["description"] = "step-instruction: the kind asked for";
    schemas["TTDCardMoveResponse"]["properties"]["history_end"]["type"] = "boolean";
    schemas["TTDCardMoveResponse"]["properties"]["history_end"]["description"] =
        "step-instruction kind over / out: the step did not end in the history; the card went to its end (the next "
        "step runs on live). truncated instead: it did not end in the 1000 frames searched, step again to go on. "
        "A step back (step-instruction dir back, reverse-step, reverse-step-over) from a card past the history's end "
        "(it stepped on live, unrecorded): the card went to the history's newest card instruction";
    schemas["TTDCardMoveResponse"]["properties"]["hit"]["type"] = "boolean";
    schemas["TTDCardMoveResponse"]["properties"]["hit"]["description"] =
        "step-instruction kind to: the card stands at the cursor (false: a card breakpoint ended the run first, or "
        "it was not reached: reached false, status no_hit, nothing moved)";
    schemas["TTDCardMoveResponse"]["properties"]["cursor"]["type"] = "integer";
    schemas["TTDCardMoveResponse"]["properties"]["cursor"]["description"] = "step-instruction kind to: the pc asked for";
    schemas["TTDCardMoveResponse"]["properties"]["over_call"]["type"] = "boolean";
    schemas["TTDCardMoveResponse"]["properties"]["over_call"]["description"] =
        "reverse-step-over: the card went back past a whole card routine (its return was the instruction before)";
    schemas["TTDCardMoveResponse"]["properties"]["skipped"]["type"] = "integer";
    schemas["TTDCardMoveResponse"]["properties"]["skipped"]["description"] =
        "reverse-step-over, over_call: the routine's card instructions passed over";
    schemas["TTDCardMoveResponse"]["properties"]["call_out_of_reach"]["type"] = "boolean";
    schemas["TTDCardMoveResponse"]["properties"]["call_out_of_reach"]["description"] =
        "reverse-step-over: the routine started before the history (or more than 1000 frames back): the card stays "
        "one instruction back, on the return";
    schemas["TTDCardMoveResponse"]["properties"]["stepped"]["type"] = "boolean";
    schemas["TTDCardMoveResponse"]["properties"]["pc"]["type"] = "integer";
    schemas["TTDCardMoveResponse"]["properties"]["text"]["type"] = "string";
    schemas["TTDCardMoveResponse"]["properties"]["frame"]["type"] = "integer";
    schemas["TTDCardMoveResponse"]["properties"]["tinframe"]["type"] = "integer";
    schemas["TTDCardMoveResponse"]["properties"]["check"]["$ref"] = "#/components/schemas/TTDCheck";

    // ---------------------------------------------------------------------
    // GET /ttd/markers response
    // ---------------------------------------------------------------------
    schemas["TTDMarkersResponse"]["type"] = "object";
    schemas["TTDMarkersResponse"]["description"] =
        "Response from GET /ttd/markers. count is len(markers); markers is "
        "the full journal of external events recorded in this session.";
    schemas["TTDMarkersResponse"]["properties"]["count"]["type"] = "integer";
    schemas["TTDMarkersResponse"]["properties"]["count"]["format"] = "uint64";
    schemas["TTDMarkersResponse"]["properties"]["markers"]["type"] = "array";
    schemas["TTDMarkersResponse"]["properties"]["markers"]["items"]["$ref"] =
        "#/components/schemas/TTDMarker";

    // ---------------------------------------------------------------------
    // TD-4 — agent bookmarks. Advisory annotations stored beside the
    // timeline (never inside the external-event journal), serialized in the
    // .ttd session, and never a replay barrier: a bookmark never appears as
    // a halt_reason.
    // ---------------------------------------------------------------------

    schemas["TTDBmk"]["type"] = "object";
    schemas["TTDBmk"]["description"] =
        "Agent bookmark: a named (frame, tinframe) annotation. Contrast with "
        "TTDMarker — bookmarks are advisory and never halt a seek.";
    schemas["TTDBmk"]["properties"]["frame"]["type"] = "integer";
    schemas["TTDBmk"]["properties"]["frame"]["format"] = "uint64";
    schemas["TTDBmk"]["properties"]["tinframe"]["type"] = "integer";
    schemas["TTDBmk"]["properties"]["tinframe"]["format"] = "uint32";
    schemas["TTDBmk"]["properties"]["label"]["type"] = "string";
    schemas["TTDBmk"]["properties"]["label"]["description"] =
            "Unique session key: non-empty, at most 63 characters.";
    schemas["TTDBmk"]["properties"]["note"]["type"] = "string";
    schemas["TTDBmk"]["properties"]["note"]["description"] = "The agent's or human's note, at most 4096 characters.";
    schemas["TTDBmk"]["properties"]["tags"]["type"] = "array";
    schemas["TTDBmk"]["properties"]["tags"]["items"]["type"] = "string";
    schemas["TTDBmk"]["properties"]["context"]["type"] = "object";
    schemas["TTDBmk"]["properties"]["context"]["nullable"] = true;
    schemas["TTDBmk"]["properties"]["context"]["description"] =
            "The machine at the bookmark's moment, taken when it was added (null: not taken): pc, sp, af, bc, de, "
            "hl, ix, iy, iff1, im, p7ffd, code_page, code_kind (rom / ram / cache), instruction, text.";
    schemas["TTDBmk"]["properties"]["watch"]["type"] = "array";
    schemas["TTDBmk"]["properties"]["watch"]["description"] =
            "Watched Z80 ranges and their bytes at the moment: {address, length, bytes[]}.";
    schemas["TTDBmk"]["properties"]["watch"]["items"]["type"] = "object";

    schemas["TTDBookmarkAddRequest"]["type"] = "object";
    schemas["TTDBookmarkAddRequest"]["description"] =
        "Request body for POST /ttd/bookmarks. When frame is omitted the "
        "bookmark is placed at the current position (mark-here).";
    schemas["TTDBookmarkAddRequest"]["properties"]["label"]["type"] = "string";
    schemas["TTDBookmarkAddRequest"]["properties"]["label"]["maxLength"] = 63;
    schemas["TTDBookmarkAddRequest"]["properties"]["label"]["minLength"] = 1;
    schemas["TTDBookmarkAddRequest"]["required"].append("label");
    schemas["TTDBookmarkAddRequest"]["properties"]["frame"]["type"] = "integer";
    schemas["TTDBookmarkAddRequest"]["properties"]["frame"]["format"] = "uint64";
    schemas["TTDBookmarkAddRequest"]["properties"]["tinframe"]["type"] = "integer";
    schemas["TTDBookmarkAddRequest"]["properties"]["tinframe"]["format"] = "uint32";
    schemas["TTDBookmarkAddRequest"]["properties"]["tinframe"]["default"] = 0;
    schemas["TTDBookmarkAddRequest"]["properties"]["note"]["type"] = "string";
    schemas["TTDBookmarkAddRequest"]["properties"]["note"]["maxLength"] = 4096;
    schemas["TTDBookmarkAddRequest"]["properties"]["tags"]["description"] =
        "Up to 8 tags of 1..31 characters (letters, digits, _ - .): a list or a comma-separated string.";
    schemas["TTDBookmarkAddRequest"]["properties"]["watch"]["description"] =
        "Up to 8 Z80 ranges address[:length] (length 1..16, hex as 0x / # / $): a list or a comma-separated string.";
    schemas["TTDBookmarkAddRequest"]["properties"]["context"]["type"] = "boolean";
    schemas["TTDBookmarkAddRequest"]["properties"]["context"]["default"] = true;
    schemas["TTDBookmarkAddRequest"]["properties"]["context"]["description"] =
        "Take the registers, the instruction and the watched bytes at the moment (another moment: one silent seek).";

    schemas["TTDBookmarkNoteRequest"]["type"] = "object";
    schemas["TTDBookmarkNoteRequest"]["description"] =
        "Request body for PUT /ttd/bookmarks/{label}: only the fields given change.";
    schemas["TTDBookmarkNoteRequest"]["properties"]["note"]["type"] = "string";
    schemas["TTDBookmarkNoteRequest"]["properties"]["append"]["type"] = "boolean";
    schemas["TTDBookmarkNoteRequest"]["properties"]["append"]["description"] = "Add the note as a new line.";
    schemas["TTDBookmarkNoteRequest"]["properties"]["tags"]["description"] = "Replace the tags.";
    schemas["TTDBookmarkNoteRequest"]["properties"]["add_tags"]["description"] = "Tags to add.";
    schemas["TTDBookmarkNoteRequest"]["properties"]["remove_tags"]["description"] = "Tags to remove.";
    schemas["TTDBookmarkNoteRequest"]["properties"]["rename"]["type"] = "string";

    schemas["TTDBookmarkExportResponse"]["type"] = "object";
    schemas["TTDBookmarkExportResponse"]["description"] =
        "Response from /ttd/export-bookmarks: the bookmarks as a WALKTHROUGH section (markdown), YAML comment lines "
        "for a game profile's header (profile) or JSON.";
    schemas["TTDBookmarkExportResponse"]["properties"]["format"]["type"] = "string";
    schemas["TTDBookmarkExportResponse"]["properties"]["count"]["type"] = "integer";
    schemas["TTDBookmarkExportResponse"]["properties"]["text"]["type"] = "string";
    schemas["TTDBookmarkExportResponse"]["properties"]["path"]["type"] = "string";
    schemas["TTDBookmarkExportResponse"]["properties"]["bytes"]["type"] = "integer";

    schemas["TTDBookmarksResponse"]["type"] = "object";
    schemas["TTDBookmarksResponse"]["description"] =
        "Response from GET /ttd/bookmarks. count is len(bookmarks); the list "
        "is time-sorted.";
    schemas["TTDBookmarksResponse"]["properties"]["count"]["type"] = "integer";
    schemas["TTDBookmarksResponse"]["properties"]["count"]["format"] = "uint64";
    schemas["TTDBookmarksResponse"]["properties"]["bookmarks"]["type"] = "array";
    schemas["TTDBookmarksResponse"]["properties"]["bookmarks"]["items"]["$ref"] =
        "#/components/schemas/TTDBmk";

    schemas["TTDBookmarkAddedResponse"]["type"] = "object";
    schemas["TTDBookmarkAddedResponse"]["description"] =
        "Response from POST /ttd/bookmarks (201 Created).";
    schemas["TTDBookmarkAddedResponse"]["properties"]["added"]["type"] = "boolean";
    schemas["TTDBookmarkAddedResponse"]["properties"]["label"]["type"] = "string";
    schemas["TTDBookmarkAddedResponse"]["properties"]["frame"]["type"] = "integer";
    schemas["TTDBookmarkAddedResponse"]["properties"]["frame"]["format"] = "uint64";
    schemas["TTDBookmarkAddedResponse"]["properties"]["tinframe"]["type"] = "integer";
    schemas["TTDBookmarkAddedResponse"]["properties"]["tinframe"]["format"] = "uint32";

    schemas["TTDBookmarkDeletedResponse"]["type"] = "object";
    schemas["TTDBookmarkDeletedResponse"]["description"] =
        "Response from DELETE /ttd/bookmarks/{label} (200 OK; unknown labels "
        "get a 404 instead).";
    schemas["TTDBookmarkDeletedResponse"]["properties"]["removed"]["type"] = "boolean";
    schemas["TTDBookmarkDeletedResponse"]["properties"]["label"]["type"] = "string";

    // ---------------------------------------------------------------------
    // Phase 4 — reverse-search + dump + instruction-step schemas
    // ---------------------------------------------------------------------

    // POST /ttd/dump
    schemas["TTDDumpRequest"]["type"] = "object";
    schemas["TTDDumpRequest"]["description"] =
        "Request body for POST /ttd/dump.";
    schemas["TTDDumpRequest"]["properties"]["path"]["type"] = "string";
    schemas["TTDDumpRequest"]["properties"]["path"]["description"] =
        "Filesystem path where the .ttd file will be written.";
    schemas["TTDDumpRequest"]["required"].append("path");
    schemas["TTDDumpRequest"]["properties"]["lineage"]["type"] = "boolean";
    schemas["TTDDumpRequest"]["properties"]["lineage"]["description"] =
        "true: only the active branch's lineage, as one linear history; default false: every branch.";

    // TTD branches
    schemas["TTDBranchRef"]["type"] = "object";
    schemas["TTDBranchRef"]["description"] = "A branch named in a reply.";
    schemas["TTDBranchRef"]["properties"]["id"]["type"] = "integer";
    schemas["TTDBranchRef"]["properties"]["id"]["description"] = "Local id in this session (0 = the trunk).";
    schemas["TTDBranchRef"]["properties"]["guid"]["type"] = "string";
    schemas["TTDBranchRef"]["properties"]["guid"]["description"] = "Stable across files and sessions.";
    schemas["TTDBranchRef"]["properties"]["name"]["type"] = "string";

    schemas["TTDBranch"]["type"] = "object";
    schemas["TTDBranch"]["description"] = "A branch with its place in the tree and its metadata.";
    schemas["TTDBranch"]["allOf"].append(Json::Value());
    schemas["TTDBranch"]["allOf"][0]["$ref"] = "#/components/schemas/TTDBranchRef";
    schemas["TTDBranch"]["properties"]["parent"]["type"] = "integer";
    schemas["TTDBranch"]["properties"]["parent"]["nullable"] = true;
    schemas["TTDBranch"]["properties"]["parent"]["description"] = "The branch it forked from; null for the trunk.";
    schemas["TTDBranch"]["properties"]["fork"]["$ref"] = "#/components/schemas/TTDTimePoint";
    schemas["TTDBranch"]["properties"]["fork"]["nullable"] = true;
    schemas["TTDBranch"]["properties"]["fork"]["description"] = "The moment it forked at; null for the trunk.";
    schemas["TTDBranch"]["properties"]["end"]["$ref"] = "#/components/schemas/TTDTimePoint";
    schemas["TTDBranch"]["properties"]["length"]["type"] = "integer";
    schemas["TTDBranch"]["properties"]["length"]["description"] = "Frames from its fork to its end.";
    schemas["TTDBranch"]["properties"]["created_by"]["type"] = "string";
    schemas["TTDBranch"]["properties"]["created_host_micros"]["type"] = "integer";
    schemas["TTDBranch"]["properties"]["reason"]["type"] = "string";
    schemas["TTDBranch"]["properties"]["run"]["type"] = "string";
    schemas["TTDBranch"]["properties"]["run"]["nullable"] = true;
    schemas["TTDBranch"]["properties"]["tags"]["type"] = "array";
    schemas["TTDBranch"]["properties"]["tags"]["items"]["type"] = "string";
    schemas["TTDBranch"]["properties"]["note"]["type"] = "string";
    schemas["TTDBranch"]["properties"]["pinned"]["type"] = "boolean";
    schemas["TTDBranch"]["properties"]["color"]["type"] = "integer";
    schemas["TTDBranch"]["properties"]["color"]["nullable"] = true;
    schemas["TTDBranch"]["properties"]["color"]["description"] =
        "An index 0..31 into the tag palette (as a bookmark's color), or null for none.";
    schemas["TTDBranch"]["properties"]["children"]["type"] = "integer";
    schemas["TTDBranch"]["properties"]["active"]["type"] = "boolean";
    schemas["TTDBranch"]["properties"]["on_lineage"]["type"] = "boolean";

    schemas["TTDBranchLineageSpan"]["type"] = "object";
    schemas["TTDBranchLineageSpan"]["properties"]["branch"]["type"] = "integer";
    schemas["TTDBranchLineageSpan"]["properties"]["from"]["$ref"] = "#/components/schemas/TTDTimePoint";

    schemas["TTDBranchesResponse"]["type"] = "object";
    schemas["TTDBranchesResponse"]["description"] =
        "Response from GET /ttd/branches: the rows of this page, total matching rows, count of all branches (1 "
        "without branches: the trunk), the active and the viewed branch ids, the active lineage, and one line per "
        "row in text ('*' marks the active one).";
    schemas["TTDBranchesResponse"]["properties"]["branches"]["type"] = "array";
    schemas["TTDBranchesResponse"]["properties"]["branches"]["items"]["$ref"] = "#/components/schemas/TTDBranch";
    for (const char* name : {"total", "count", "active", "viewed"})
        schemas["TTDBranchesResponse"]["properties"][name]["type"] = "integer";
    schemas["TTDBranchesResponse"]["properties"]["previous"]["type"] = "integer";
    schemas["TTDBranchesResponse"]["properties"]["previous"]["nullable"] = true;
    schemas["TTDBranchesResponse"]["properties"]["previous"]["description"] =
        "The branch POST /ttd/branches/switch {to: previous} goes to (the branch left last); null: none";
    schemas["TTDBranchesResponse"]["properties"]["lineage"]["type"] = "array";
    schemas["TTDBranchesResponse"]["properties"]["lineage"]["items"]["$ref"] =
        "#/components/schemas/TTDBranchLineageSpan";
    schemas["TTDBranchesResponse"]["properties"]["forks_here"]["type"] = "array";
    schemas["TTDBranchesResponse"]["properties"]["forks_here"]["description"] =
        "The branches leaving the shown timeline at the current moment's frame (a debugger's 'fork here'): a branch "
        "forking there, or the parent's future the lineage left there; frames: its length past the fork.";
    schemas["TTDBranchesResponse"]["properties"]["forks_here"]["items"]["type"] = "object";
    schemas["TTDBranchesResponse"]["properties"]["forks_here"]["items"]["properties"]["id"]["type"] = "integer";
    schemas["TTDBranchesResponse"]["properties"]["forks_here"]["items"]["properties"]["name"]["type"] = "string";
    schemas["TTDBranchesResponse"]["properties"]["forks_here"]["items"]["properties"]["frames"]["type"] = "integer";
    schemas["TTDBranchesResponse"]["properties"]["text"]["type"] = "string";

    schemas["TTDBranchResponse"]["type"] = "object";
    schemas["TTDBranchResponse"]["description"] =
        "One branch: GET /ttd/branches/{branch} (with active, viewed, lineage) and PATCH (with updated).";
    schemas["TTDBranchResponse"]["properties"]["branch"]["$ref"] = "#/components/schemas/TTDBranch";
    schemas["TTDBranchResponse"]["properties"]["updated"]["type"] = "boolean";
    schemas["TTDBranchResponse"]["properties"]["text"]["type"] = "string";

    schemas["TTDBranchUpdateRequest"]["type"] = "object";
    schemas["TTDBranchUpdateRequest"]["description"] =
        "Request body for PATCH /ttd/branches/{branch}: only the fields given change.";
    schemas["TTDBranchUpdateRequest"]["properties"]["name"]["type"] = "string";
    schemas["TTDBranchUpdateRequest"]["properties"]["name"]["description"] = "The new name (unique in the session).";
    schemas["TTDBranchUpdateRequest"]["properties"]["note"]["type"] = "string";
    schemas["TTDBranchUpdateRequest"]["properties"]["tags"]["description"] = "Replace the tags (a list or a, b).";
    schemas["TTDBranchUpdateRequest"]["properties"]["add_tags"]["description"] = "Tags to add.";
    schemas["TTDBranchUpdateRequest"]["properties"]["remove_tags"]["description"] = "Tags to remove.";
    schemas["TTDBranchUpdateRequest"]["properties"]["pinned"]["type"] = "boolean";
    schemas["TTDBranchUpdateRequest"]["properties"]["pinned"]["description"] =
        "A pinned branch survives a prune and a delete without force.";
    schemas["TTDBranchUpdateRequest"]["properties"]["color"]["type"] = "integer";
    schemas["TTDBranchUpdateRequest"]["properties"]["color"]["nullable"] = true;
    schemas["TTDBranchUpdateRequest"]["properties"]["color"]["description"] =
        "The branch's color: an index 0..31 into the tag palette (as a bookmark's); null, -1 or \"none\" clears it.";

    schemas["TTDBranchSwitchRequest"]["type"] = "object";
    schemas["TTDBranchSwitchRequest"]["description"] =
        "Request body for POST /ttd/branches/{branch}/switch (optional): the moment on the branch, default its end.";
    schemas["TTDBranchSwitchRequest"]["properties"]["frame"]["type"] = "integer";
    schemas["TTDBranchSwitchRequest"]["properties"]["tinframe"]["type"] = "integer";

    schemas["TTDBranchSwitchRelativeRequest"]["type"] = "object";
    schemas["TTDBranchSwitchRelativeRequest"]["description"] = "Request body for POST /ttd/branches/switch.";
    schemas["TTDBranchSwitchRelativeRequest"]["required"].append("to");
    schemas["TTDBranchSwitchRelativeRequest"]["properties"]["to"]["type"] = "string";
    for (const char* to : {"previous", "next_sibling", "prev_sibling"})
        schemas["TTDBranchSwitchRelativeRequest"]["properties"]["to"]["enum"].append(to);

    schemas["TTDBranchSwitchResponse"]["type"] = "object";
    schemas["TTDBranchSwitchResponse"]["description"] = "Response from POST /ttd/branches/{branch}/switch.";
    schemas["TTDBranchSwitchResponse"]["properties"]["switched"]["type"] = "boolean";
    schemas["TTDBranchSwitchResponse"]["properties"]["branch"]["$ref"] = "#/components/schemas/TTDBranch";
    schemas["TTDBranchSwitchResponse"]["properties"]["arrived_at"]["$ref"] = "#/components/schemas/TTDTimePoint";
    schemas["TTDBranchSwitchResponse"]["properties"]["fork_frame"]["type"] = "integer";
    schemas["TTDBranchSwitchResponse"]["properties"]["fork_frame"]["description"] =
        "to=next_sibling / prev_sibling: the frame of the fork the siblings leave from";
    schemas["TTDBranchSwitchResponse"]["properties"]["siblings"]["type"] = "integer";
    schemas["TTDBranchSwitchResponse"]["properties"]["siblings"]["description"] =
        "to=next_sibling / prev_sibling: how many branches leave that fork, the lineage's own included";
    schemas["TTDBranchSwitchResponse"]["properties"]["state"]["type"] = "string";
    schemas["TTDBranchSwitchResponse"]["properties"]["check"]["$ref"] = "#/components/schemas/TTDCheck";
    schemas["TTDBranchSwitchResponse"]["properties"]["text"]["type"] = "string";

    schemas["TTDBranchDeletedResponse"]["type"] = "object";
    schemas["TTDBranchDeletedResponse"]["description"] =
        "Response from DELETE /ttd/branches/{branch}: the branch and its descendants that went.";
    schemas["TTDBranchDeletedResponse"]["properties"]["deleted"]["type"] = "boolean";
    schemas["TTDBranchDeletedResponse"]["properties"]["removed"]["type"] = "array";
    schemas["TTDBranchDeletedResponse"]["properties"]["removed"]["items"]["type"] = "integer";
    schemas["TTDBranchDeletedResponse"]["properties"]["removed_names"]["type"] = "array";
    schemas["TTDBranchDeletedResponse"]["properties"]["removed_names"]["items"]["type"] = "string";
    schemas["TTDBranchDeletedResponse"]["properties"]["text"]["type"] = "string";

    schemas["TTDBranchRef"]["type"] = "object";
    schemas["TTDBranchRef"]["description"] = "A branch named in an answer: its local id, its GUID and its name.";
    schemas["TTDBranchRef"]["properties"]["id"]["type"] = "integer";
    schemas["TTDBranchRef"]["properties"]["guid"]["type"] = "string";
    schemas["TTDBranchRef"]["properties"]["name"]["type"] = "string";

    schemas["TTDBranchInfoResponse"]["type"] = "object";
    schemas["TTDBranchInfoResponse"]["description"] =
        "Response from GET /ttd/branches/{branch}: the branch, its children (with fork and length), its ancestors "
        "from the trunk, its files in the recording's folder (none for a loaded session: its history is the file).";
    schemas["TTDBranchInfoResponse"]["properties"]["branch"]["$ref"] = "#/components/schemas/TTDBranch";
    schemas["TTDBranchInfoResponse"]["properties"]["children"]["type"] = "array";
    schemas["TTDBranchInfoResponse"]["properties"]["children"]["items"]["$ref"] = "#/components/schemas/TTDBranchRef";
    schemas["TTDBranchInfoResponse"]["properties"]["ancestors"]["type"] = "array";
    schemas["TTDBranchInfoResponse"]["properties"]["ancestors"]["items"]["$ref"] = "#/components/schemas/TTDBranchRef";
    schemas["TTDBranchInfoResponse"]["properties"]["files"]["type"] = "array";
    schemas["TTDBranchInfoResponse"]["properties"]["files"]["items"]["type"] = "object";
    schemas["TTDBranchInfoResponse"]["properties"]["files"]["items"]["properties"]["name"]["type"] = "string";
    schemas["TTDBranchInfoResponse"]["properties"]["files"]["items"]["properties"]["bytes"]["type"] = "integer";
    schemas["TTDBranchInfoResponse"]["properties"]["file_bytes"]["type"] = "integer";
    schemas["TTDBranchInfoResponse"]["properties"]["folder"]["type"] = "string";
    schemas["TTDBranchInfoResponse"]["properties"]["folder"]["nullable"] = true;
    schemas["TTDBranchInfoResponse"]["properties"]["active"]["type"] = "integer";
    schemas["TTDBranchInfoResponse"]["properties"]["text"]["type"] = "string";

    schemas["TTDBranchCreateRequest"]["type"] = "object";
    schemas["TTDBranchCreateRequest"]["description"] =
        "Request body for POST /ttd/branches: every field optional (an empty body forks where the machine stands).";
    for (const char* name : {"frame", "tinframe", "run_frames"})
        schemas["TTDBranchCreateRequest"]["properties"][name]["type"] = "integer";
    for (const char* name : {"branch", "name", "reason", "note", "run", "created_by", "media"})
        schemas["TTDBranchCreateRequest"]["properties"][name]["type"] = "string";
    for (const char* name : {"pinned", "go_back"})
        schemas["TTDBranchCreateRequest"]["properties"][name]["type"] = "boolean";
    schemas["TTDBranchCreateRequest"]["properties"]["frame"]["description"] =
        "The moment (with tinframe, default 0); default where the machine stands.";
    schemas["TTDBranchCreateRequest"]["properties"]["branch"]["description"] =
        "The branch whose lineage holds the moment (id, GUID or name); default the active one.";
    schemas["TTDBranchCreateRequest"]["properties"]["reason"]["description"] =
        "Why: stored as 'create: <reason>'.";
    schemas["TTDBranchCreateRequest"]["properties"]["run"]["description"] =
        "A run id (an analyzer's): branch-prune {run} removes the run's branches.";
    schemas["TTDBranchCreateRequest"]["properties"]["created_by"]["description"] = "Default: webapi.";
    schemas["TTDBranchCreateRequest"]["properties"]["media"]["description"] =
        "ask | empty (default) | keep: a medium that cannot go back to the moment (as POST /ttd/resume).";
    schemas["TTDBranchCreateRequest"]["properties"]["run_frames"]["description"] =
        "0..10000: run the new branch headless this many frames; the branch records it.";
    schemas["TTDBranchCreateRequest"]["properties"]["tags"]["type"] = "array";
    schemas["TTDBranchCreateRequest"]["properties"]["tags"]["items"]["type"] = "string";
    schemas["TTDBranchCreateRequest"]["properties"]["input"]["type"] = "array";
    schemas["TTDBranchCreateRequest"]["properties"]["input"]["items"]["type"] = "string";
    schemas["TTDBranchCreateRequest"]["properties"]["input"]["description"] =
        "Key changes during the run, frames from its start: 'frame:key[+key][:hold|:down|:up]' (a tap held 2 "
        "frames by default; keys as the keyboard routes name them, joy.<button> for a joystick button), or "
        "'frame:release_all'. Needs run_frames.";
    for (const char* name : {"poke", "regs"})
    {
        schemas["TTDBranchCreateRequest"]["properties"][name]["type"] = "array";
        schemas["TTDBranchCreateRequest"]["properties"][name]["items"]["type"] = "string";
    }
    schemas["TTDBranchCreateRequest"]["properties"]["poke"]["description"] =
        "Bytes written (CPU view) at the fork, before the run: 'address=byte'. A tool edit the branch records.";
    schemas["TTDBranchCreateRequest"]["properties"]["regs"]["description"] =
        "CPU registers set at the fork, before the run: 'name=value' (the debugger's register names).";
    schemas["TTDBranchCreateRequest"]["properties"]["read"]["type"] = "array";
    schemas["TTDBranchCreateRequest"]["properties"]["read"]["items"]["type"] = "string";
    schemas["TTDBranchCreateRequest"]["properties"]["read"]["description"] =
        "Memory to read where the run ended (CPU view): 'address[:length]', length 1..256.";
    schemas["TTDBranchCreateRequest"]["properties"]["go_back"]["description"] =
        "After the run, back on the branch and at the moment the machine stood on before.";

    schemas["TTDBranchCreateResponse"]["type"] = "object";
    schemas["TTDBranchCreateResponse"]["description"] = "Response from POST /ttd/branches.";
    schemas["TTDBranchCreateResponse"]["properties"]["created"]["type"] = "boolean";
    schemas["TTDBranchCreateResponse"]["properties"]["branch"]["$ref"] = "#/components/schemas/TTDBranch";
    schemas["TTDBranchCreateResponse"]["properties"]["parent"]["$ref"] = "#/components/schemas/TTDBranchRef";
    schemas["TTDBranchCreateResponse"]["properties"]["at"]["$ref"] = "#/components/schemas/TTDTimePoint";
    schemas["TTDBranchCreateResponse"]["properties"]["end"]["$ref"] = "#/components/schemas/TTDTimePoint";
    schemas["TTDBranchCreateResponse"]["properties"]["returned_to"]["$ref"] = "#/components/schemas/TTDTimePoint";
    schemas["TTDBranchCreateResponse"]["properties"]["ran_frames"]["type"] = "integer";
    schemas["TTDBranchCreateResponse"]["properties"]["aborted"]["type"] = "boolean";
    schemas["TTDBranchCreateResponse"]["properties"]["aborted"]["description"] =
        "The run stopped early: the user took control back.";
    schemas["TTDBranchCreateResponse"]["properties"]["reads"]["type"] = "array";
    schemas["TTDBranchCreateResponse"]["properties"]["reads"]["items"]["type"] = "object";
    schemas["TTDBranchCreateResponse"]["properties"]["reads"]["items"]["properties"]["address"]["type"] = "integer";
    schemas["TTDBranchCreateResponse"]["properties"]["reads"]["items"]["properties"]["length"]["type"] = "integer";
    schemas["TTDBranchCreateResponse"]["properties"]["reads"]["items"]["properties"]["bytes"]["type"] = "array";
    schemas["TTDBranchCreateResponse"]["properties"]["reads"]["items"]["properties"]["bytes"]["items"]["type"] =
        "integer";
    schemas["TTDBranchCreateResponse"]["properties"]["reads"]["items"]["properties"]["hex"]["type"] = "string";
    schemas["TTDBranchCreateResponse"]["properties"]["needs_decision"]["type"] = "boolean";
    schemas["TTDBranchCreateResponse"]["properties"]["media"]["type"] = "array";
    schemas["TTDBranchCreateResponse"]["properties"]["media"]["items"]["type"] = "object";
    schemas["TTDBranchCreateResponse"]["properties"]["state"]["type"] = "string";
    schemas["TTDBranchCreateResponse"]["properties"]["text"]["type"] = "string";

    schemas["TTDBranchPruneRequest"]["type"] = "object";
    schemas["TTDBranchPruneRequest"]["description"] =
        "Request body for POST /ttd/branches/prune: the GET /ttd/branches filter (at least one criterion) and dry_run.";
    for (const char* name : {"scope", "created_by", "run", "name_prefix"})
        schemas["TTDBranchPruneRequest"]["properties"][name]["type"] = "string";
    for (const char* name : {"min_length", "max_length", "created_after", "created_before"})
        schemas["TTDBranchPruneRequest"]["properties"][name]["type"] = "integer";
    schemas["TTDBranchPruneRequest"]["properties"]["tag"]["description"] = "A tag or a list: every one of them.";
    schemas["TTDBranchPruneRequest"]["properties"]["pinned"]["type"] = "boolean";
    schemas["TTDBranchPruneRequest"]["properties"]["dry_run"]["type"] = "boolean";
    schemas["TTDBranchPruneRequest"]["properties"]["dry_run"]["description"] = "Default true: nothing goes.";

    schemas["TTDBranchPruneResponse"]["type"] = "object";
    schemas["TTDBranchPruneResponse"]["description"] = "Response from POST /ttd/branches/prune.";
    schemas["TTDBranchPruneResponse"]["properties"]["dry_run"]["type"] = "boolean";
    for (const char* name : {"would_delete", "deleted"})
    {
        schemas["TTDBranchPruneResponse"]["properties"][name]["type"] = "array";
        schemas["TTDBranchPruneResponse"]["properties"][name]["items"]["$ref"] = "#/components/schemas/TTDBranchRef";
    }
    schemas["TTDBranchPruneResponse"]["properties"]["would_delete"]["description"] =
        "A dry run: the branches that would go (with their descendants), each with its length.";
    schemas["TTDBranchPruneResponse"]["properties"]["kept"]["type"] = "array";
    schemas["TTDBranchPruneResponse"]["properties"]["kept"]["description"] =
        "Picked but kept: on the active lineage, pinned, or holding one of those; reason says which.";
    schemas["TTDBranchPruneResponse"]["properties"]["kept"]["items"]["$ref"] = "#/components/schemas/TTDBranchRef";
    for (const char* name : {"frames", "file_bytes", "memory_bytes_freed"})
        schemas["TTDBranchPruneResponse"]["properties"][name]["type"] = "integer";
    schemas["TTDBranchPruneResponse"]["properties"]["text"]["type"] = "string";

    schemas["TTDDumpResponse"]["type"] = "object";
    schemas["TTDDumpResponse"]["description"] =
        "Response from POST /ttd/dump.";
    schemas["TTDDumpResponse"]["properties"]["ok"]["type"] = "boolean";
    schemas["TTDDumpResponse"]["properties"]["path"]["type"] = "string";
    schemas["TTDDumpResponse"]["properties"]["bytes"]["type"] = "integer";
    schemas["TTDDumpResponse"]["properties"]["bytes"]["format"] = "int64";
    schemas["TTDDumpResponse"]["properties"]["error"]["type"] = "string";

    // POST /ttd/load
    schemas["TTDLoadRequest"]["type"] = "object";
    schemas["TTDLoadRequest"]["description"] =
        "Request body for POST /ttd/load.";
    schemas["TTDLoadRequest"]["properties"]["path"]["type"] = "string";
    schemas["TTDLoadRequest"]["properties"]["path"]["description"] =
        "Filesystem path of the .ttd file to restore.";
    schemas["TTDLoadRequest"]["required"].append("path");

    schemas["TTDLoadResponse"]["type"] = "object";
    schemas["TTDLoadResponse"]["description"] =
        "Response from POST /ttd/load.";
    schemas["TTDLoadResponse"]["properties"]["ok"]["type"] = "boolean";
    schemas["TTDLoadResponse"]["properties"]["path"]["type"] = "string";
    schemas["TTDLoadResponse"]["properties"]["checkpoint_count"]["type"] = "integer";
    schemas["TTDLoadResponse"]["properties"]["checkpoint_count"]["format"] = "uint64";
    schemas["TTDLoadResponse"]["properties"]["session_start_frame"]["type"] = "integer";
    schemas["TTDLoadResponse"]["properties"]["session_start_frame"]["format"] = "uint64";
    schemas["TTDLoadResponse"]["properties"]["current_end_frame"]["type"] = "integer";
    schemas["TTDLoadResponse"]["properties"]["current_end_frame"]["format"] = "uint64";
    schemas["TTDLoadResponse"]["properties"]["state"]["type"] = "string";
    schemas["TTDLoadResponse"]["properties"]["error"]["type"] = "string";

    // POST /ttd/port-events
    schemas["TTDPortEventsRequest"]["type"] = "object";
    schemas["TTDPortEventsRequest"]["required"].append("event");
    schemas["TTDPortEventsRequest"]["properties"]["event"]["type"] = "string";
    for (const char* e : {"key", "ear", "ay-read", "ay-write", "ay-select", "border", "beeper", "in", "out"})
        schemas["TTDPortEventsRequest"]["properties"]["event"]["enum"].append(e);
    schemas["TTDPortEventsRequest"]["properties"]["event"]["description"] =
        "key: the program saw a key down (once per press); ear: it saw the tape (EAR) bit change; "
        "ay-read / ay-write: IN from #FFFD / OUT to #BFFD; ay-select: OUT to #FFFD; border / beeper: "
        "OUT #FE changed the border color / beeper bit; in / out: every IN / OUT (narrow with the filters)";
    schemas["TTDPortEventsRequest"]["properties"]["arg"]["type"] = "string";
    schemas["TTDPortEventsRequest"]["properties"]["arg"]["description"] =
        "key: a matrix key name ('a', 'enter', 'space', 'caps', 'symbol'...; none = any key); "
        "ay-read / ay-write / ay-select: an AY register 0..15";
    schemas["TTDPortEventsRequest"]["properties"]["limit"]["type"] = "integer";
    schemas["TTDPortEventsRequest"]["properties"]["limit"]["description"] = "Hits to return, 1..1000000 (default 100)";
    schemas["TTDPortEventsRequest"]["properties"]["newest"]["type"] = "boolean";
    schemas["TTDPortEventsRequest"]["properties"]["newest"]["description"] = "The last hits, newest first, instead of the first ones";
    schemas["TTDPortEventsRequest"]["properties"]["from"]["type"] = "string";
    schemas["TTDPortEventsRequest"]["properties"]["from"]["description"] = "Window start: a frame, or 'frame:tinframe'";
    schemas["TTDPortEventsRequest"]["properties"]["to"]["type"] = "string";
    schemas["TTDPortEventsRequest"]["properties"]["to"]["description"] = "Window end (inclusive): a frame, or 'frame:tinframe'";
    schemas["TTDPortEventsRequest"]["properties"]["port"]["type"] = "string";
    schemas["TTDPortEventsRequest"]["properties"]["port"]["description"] = "Port filter: (port & port_mask) == port; port alone: an exact port";
    schemas["TTDPortEventsRequest"]["properties"]["port_mask"]["type"] = "string";
    schemas["TTDPortEventsRequest"]["properties"]["value"]["type"] = "string";
    schemas["TTDPortEventsRequest"]["properties"]["value"]["description"] = "Value filter: (value & value_mask) == value (sets match=equals)";
    schemas["TTDPortEventsRequest"]["properties"]["value_mask"]["type"] = "string";
    schemas["TTDPortEventsRequest"]["properties"]["match"]["type"] = "string";
    for (const char* m : {"any", "equals", "any-clear", "any-set"})
        schemas["TTDPortEventsRequest"]["properties"]["match"]["enum"].append(m);
    schemas["TTDPortEventsRequest"]["properties"]["trigger"]["type"] = "string";
    for (const char* t : {"every", "rising", "change"})
        schemas["TTDPortEventsRequest"]["properties"]["trigger"]["enum"].append(t);
    schemas["TTDPortEventsRequest"]["properties"]["trigger"]["description"] =
        "every: each matching access; rising: the value test passes and did not at the previous access "
        "of the same port; change: the masked value differs from the previous access of the same port";
    schemas["TTDPortEventsRequest"]["properties"]["stream_mask"]["type"] = "string";
    schemas["TTDPortEventsRequest"]["properties"]["stream_mask"]["description"] =
        "Address bits that separate streams for rising / change: 0xFFFF = every port address "
        "(keyboard half-rows, the default for raw queries); 0x0001 = the ULA's port whatever "
        "the high byte (what ear, border and beeper use)";
    schemas["TTDPortEventsRequest"]["properties"]["ay_register"]["type"] = "integer";
    schemas["TTDPortEventsRequest"]["properties"]["ay_register"]["description"] = "Only accesses while this AY register (0..15) is selected";
    schemas["TTDPortEventsRequest"]["properties"]["file"]["type"] = "string";
    schemas["TTDPortEventsRequest"]["properties"]["file"]["description"] =
        "A .ttd file on the emulator's machine to search instead of the current session. It is read and "
        "checked like a load but not loaded: the session is untouched, and it works while recording. "
        "400 when the file cannot be read or has no port journals";
    schemas["TTDPortEventsRequest"]["properties"]["context"]["type"] = "boolean";
    schemas["TTDPortEventsRequest"]["properties"]["context"]["description"] =
        "Each hit's registers and stack_top at its IN / OUT instruction, replayed with the machine put back. Default "
        "on, off while a recording runs (true pauses it, as browsing does) and for a file (true: 400)";

    schemas["TTDPortEventHit"]["type"] = "object";
    schemas["TTDPortEventHit"]["properties"]["index"]["type"] = "integer";
    schemas["TTDPortEventHit"]["properties"]["index"]["description"] = "Position in the IN or OUT journal";
    schemas["TTDPortEventHit"]["properties"]["frame"]["type"] = "integer";
    schemas["TTDPortEventHit"]["properties"]["tinframe"]["type"] = "integer";
    schemas["TTDPortEventHit"]["properties"]["tinframe"]["description"] = "T-state in the frame at the model's top clock (TTD time)";
    schemas["TTDPortEventHit"]["properties"]["port"]["type"] = "integer";
    schemas["TTDPortEventHit"]["properties"]["value"]["type"] = "integer";
    schemas["TTDPortEventHit"]["properties"]["value"]["description"] = "The value read (as the CPU got it) or written";
    schemas["TTDPortEventHit"]["properties"]["pc"]["type"] = "integer";
    schemas["TTDPortEventHit"]["properties"]["pc"]["description"] = "Address of the IN / OUT instruction";
    schemas["TTDPortEventHit"]["properties"]["ay_register"]["type"] = "integer";
    schemas["TTDPortEventHit"]["properties"]["ay_register"]["description"] = "AY register selected at the access (AY queries only)";
    schemas["TTDPortEventHit"]["properties"]["device"]["type"] = "string";
    schemas["TTDPortEventHit"]["properties"]["device"]["nullable"] = true;
    schemas["TTDPortEventHit"]["properties"]["device"]["description"] =
        "The device the machine's port map gives the port (null when no row decodes it, or for a file)";
    schemas["TTDPortEventHit"]["properties"]["tags"]["type"] = "array";
    schemas["TTDPortEventHit"]["properties"]["tags"]["items"]["type"] = "string";
    schemas["TTDPortEventHit"]["properties"]["tags"]["description"] = "The port map row's tags (keyboard, ay, storage, ...)";
    schemas["TTDPortEventHit"]["properties"]["what"]["type"] = "string";
    schemas["TTDPortEventHit"]["properties"]["what"]["description"] =
        "What the access did, in words: 'keyboard: half-row A-G, keys down: a', 'AY: select register 7 (mixer)', "
        "'FDC: command Read sector (#80)', 'paging: RAM 3 at #C000, screen 5, ROM 1', 'border blue, MIC 0, beeper 0'";
    schemas["TTDPortEventHit"]["properties"]["rows"]["type"] = "integer";
    schemas["TTDPortEventHit"]["properties"]["rows"]["description"] =
        "A read of the ULA (even port): the keyboard half-rows its address selects, bit n = A(8+n) low "
        "(0 = CAPS..V, 7 = SPACE..B)";
    schemas["TTDPortEventHit"]["properties"]["keys"]["type"] = "array";
    schemas["TTDPortEventHit"]["properties"]["keys"]["items"]["type"] = "string";
    schemas["TTDPortEventHit"]["properties"]["keys"]["description"] =
        "A read of the ULA: the keys it saw down, by the names 'key' takes; empty when it read several half-rows "
        "(a 0 bit cannot tell their keys apart)";
    schemas["TTDPortEventHit"]["properties"]["registers"]["type"] = "object";
    for (const char* r : {"af", "bc", "de", "hl", "ix", "iy", "sp"})
        schemas["TTDPortEventHit"]["properties"]["registers"]["properties"][r]["type"] = "integer";
    schemas["TTDPortEventHit"]["properties"]["registers"]["description"] =
        "context: the registers at the instruction's M1, before it ran";
    schemas["TTDPortEventHit"]["properties"]["stack_top"]["type"] = "integer";
    schemas["TTDPortEventHit"]["properties"]["stack_top"]["description"] =
        "context: the word at SP - the caller's return address when the routine pushed nothing";
    schemas["TTDPortEventHit"]["properties"]["context_error"]["type"] = "string";
    schemas["TTDPortEventHit"]["properties"]["context_error"]["description"] =
        "context: why this hit has none (a replay barrier before it)";

    schemas["TTDPortEventsResponse"]["type"] = "object";
    schemas["TTDPortEventsResponse"]["properties"]["event"]["type"] = "string";
    schemas["TTDPortEventsResponse"]["properties"]["direction"]["type"] = "string";
    schemas["TTDPortEventsResponse"]["properties"]["direction"]["enum"].append("in");
    schemas["TTDPortEventsResponse"]["properties"]["direction"]["enum"].append("out");
    schemas["TTDPortEventsResponse"]["properties"]["count"]["type"] = "integer";
    schemas["TTDPortEventsResponse"]["properties"]["truncated"]["type"] = "boolean";
    schemas["TTDPortEventsResponse"]["properties"]["truncated"]["description"] = "More hits than 'limit'";
    schemas["TTDPortEventsResponse"]["properties"]["scanned"]["type"] = "integer";
    schemas["TTDPortEventsResponse"]["properties"]["scanned"]["description"] = "Journal records examined";
    schemas["TTDPortEventsResponse"]["properties"]["context"]["type"] = "boolean";
    schemas["TTDPortEventsResponse"]["properties"]["context"]["description"] = "The hits carry registers and stack_top";
    schemas["TTDPortEventsResponse"]["properties"]["hits"]["type"] = "array";
    schemas["TTDPortEventsResponse"]["properties"]["hits"]["items"]["$ref"] = "#/components/schemas/TTDPortEventHit";

    // POST /ttd/find-last
    schemas["TTDFindLastRequest"]["type"] = "object";
    schemas["TTDFindLastRequest"]["description"] =
        "Request body for POST /ttd/find-last. At least one of addr, addr_from, addr_to, pc_from, pc_to, "
        "value is required. addr, addr_from, addr_to, value, pc_from and pc_to may also be strings: decimal, "
        "\"0x..\", \"#..\" or \"$..\". For writes the write journal answers only when it holds every write "
        "of the session; otherwise the search replays history (slower, same answer).";
    schemas["TTDFindLastRequest"]["properties"]["addr"]["type"] = "integer";
    schemas["TTDFindLastRequest"]["properties"]["addr"]["format"] = "uint16";
    schemas["TTDFindLastRequest"]["properties"]["addr"]["description"] =
        "Single memory address to search for (optional if addr_from/to or pc_from/to are provided).";
    schemas["TTDFindLastRequest"]["properties"]["addr_from"]["type"] = "integer";
    schemas["TTDFindLastRequest"]["properties"]["addr_from"]["format"] = "uint16";
    schemas["TTDFindLastRequest"]["properties"]["addr_from"]["description"] =
        "Start of memory address range (optional, default 0).";
    schemas["TTDFindLastRequest"]["properties"]["addr_to"]["type"] = "integer";
    schemas["TTDFindLastRequest"]["properties"]["addr_to"]["format"] = "uint16";
    schemas["TTDFindLastRequest"]["properties"]["addr_to"]["description"] =
        "End of memory address range (optional, default 65535).";
    schemas["TTDFindLastRequest"]["properties"]["access"]["type"] = "string";
    schemas["TTDFindLastRequest"]["properties"]["access"]["enum"].append("write");
    schemas["TTDFindLastRequest"]["properties"]["access"]["enum"].append("read");
    schemas["TTDFindLastRequest"]["properties"]["access"]["enum"].append("execute");
    schemas["TTDFindLastRequest"]["properties"]["access"]["enum"].append("io");
    schemas["TTDFindLastRequest"]["properties"]["access"]["default"] = "write";
    schemas["TTDFindLastRequest"]["properties"]["value"]["type"] = "integer";
    schemas["TTDFindLastRequest"]["properties"]["value"]["format"] = "uint8";
    schemas["TTDFindLastRequest"]["properties"]["pc_from"]["type"] = "integer";
    schemas["TTDFindLastRequest"]["properties"]["pc_from"]["format"] = "uint16";
    schemas["TTDFindLastRequest"]["properties"]["pc_to"]["type"] = "integer";
    schemas["TTDFindLastRequest"]["properties"]["pc_to"]["format"] = "uint16";
    schemas["TTDFindLastRequest"]["properties"]["before_frame"]["type"] = "integer";
    schemas["TTDFindLastRequest"]["properties"]["before_frame"]["format"] = "uint64";
    schemas["TTDFindLastRequest"]["properties"]["before_tin"]["type"] = "integer";
    schemas["TTDFindLastRequest"]["properties"]["before_tin"]["format"] = "uint32";
    schemas["TTDFindLastRequest"]["properties"]["phys_page"]["oneOf"][0]["type"] = "integer";
    schemas["TTDFindLastRequest"]["properties"]["phys_page"]["oneOf"][0]["minimum"] = 0;
    schemas["TTDFindLastRequest"]["properties"]["phys_page"]["oneOf"][0]["maximum"] = 255;
    schemas["TTDFindLastRequest"]["properties"]["phys_page"]["oneOf"][1]["type"] = "string";
    schemas["TTDFindLastRequest"]["properties"]["phys_page"]["oneOf"][1]["enum"].append("rom");
    schemas["TTDFindLastRequest"]["properties"]["phys_page"]["description"] =
        "Physical RAM page 0..255, or \"rom\" (the bucket all ROM shares: reads and instruction starts); 400 "
        "otherwise. Pins the search to one page, so a banked address does not answer with another page's access.";
    schemas["TTDFindLastRequest"]["properties"]["before"]["type"] = "integer";
    schemas["TTDFindLastRequest"]["properties"]["before"]["format"] = "uint64";
    schemas["TTDFindLastRequest"]["properties"]["before"]["description"] =
        "At or before this machine time (a hit's t, or next_before of a cut list); instead of before_frame";
    schemas["TTDFindLastRequest"]["properties"]["from_frame"]["type"] = "integer";
    schemas["TTDFindLastRequest"]["properties"]["from_frame"]["format"] = "uint64";
    schemas["TTDFindLastRequest"]["properties"]["from_frame"]["description"] = "Do not look older than this frame's start";
    schemas["TTDFindLastRequest"]["properties"]["all"]["type"] = "boolean";
    schemas["TTDFindLastRequest"]["properties"]["all"]["description"] =
        "Every match newest first (up to limit) in hits[]; the machine does not move";
    schemas["TTDFindLastRequest"]["properties"]["changes_only"]["type"] = "boolean";
    schemas["TTDFindLastRequest"]["properties"]["changes_only"]["description"] =
        "access write only: skip a write that stored the byte already there; each hit carries old_value";
    schemas["TTDFindLastRequest"]["properties"]["limit"]["type"] = "integer";
    schemas["TTDFindLastRequest"]["properties"]["limit"]["minimum"] = 1;
    schemas["TTDFindLastRequest"]["properties"]["limit"]["maximum"] = 10000;
    schemas["TTDFindLastRequest"]["properties"]["limit"]["default"] = 100;
    schemas["TTDFindLastRequest"]["properties"]["space"]["type"] = "string";
    schemas["TTDFindLastRequest"]["properties"]["space"]["enum"] = Json::Value(Json::arrayValue);
    for (const char* space : {"ram", "vram", "cache"})
        schemas["TTDFindLastRequest"]["properties"]["space"]["enum"].append(space);
    schemas["TTDFindLastRequest"]["properties"]["space"]["description"] =
        "The memory searched: ram (default, Z80 addresses), vram (the Sprinter's 256 KB video RAM) or cache (its "
        "64 KB fast RAM). For vram / cache, addr / addr_from / addr_to are offsets in that memory, inside one 16 KB "
        "page; not with phys_page.";

    schemas["TTDFindLastResponse"]["type"] = "object";
    schemas["TTDFindLastResponse"]["description"] =
        "Response from POST /ttd/find-last. On a hit: found true plus frame, tinframe, pc, value, phys_page, "
        "access, space, and addr (space ram) or offset (space vram / cache). No match: found false. A replay barrier (marker) stopped the search before any match: found "
        "false, blocked true, marker_frame, marker_tinframe, marker_kind, marker_reason.";
    schemas["TTDFindLastResponse"]["properties"]["found"]["type"] = "boolean";
    schemas["TTDFindLastResponse"]["properties"]["frame"]["type"] = "integer";
    schemas["TTDFindLastResponse"]["properties"]["frame"]["format"] = "uint64";
    schemas["TTDFindLastResponse"]["properties"]["tinframe"]["type"] = "integer";
    schemas["TTDFindLastResponse"]["properties"]["tinframe"]["format"] = "uint32";
    schemas["TTDFindLastResponse"]["properties"]["pc"]["type"] = "integer";
    schemas["TTDFindLastResponse"]["properties"]["pc"]["format"] = "uint16";
    schemas["TTDFindLastResponse"]["properties"]["value"]["type"] = "integer";
    schemas["TTDFindLastResponse"]["properties"]["value"]["format"] = "uint8";
    schemas["TTDFindLastResponse"]["properties"]["phys_page"]["type"] = "integer";
    schemas["TTDFindLastResponse"]["properties"]["phys_page"]["format"] = "uint16";
    schemas["TTDFindLastResponse"]["properties"]["phys_page"]["nullable"] = true;
    schemas["TTDFindLastResponse"]["properties"]["phys_page"]["description"] =
        "Physical RAM page 0..255 of the access; null when it had no RAM page (ROM, I/O, space vram / cache)";
    schemas["TTDFindLastResponse"]["properties"]["space"]["type"] = "string";
    schemas["TTDFindLastResponse"]["properties"]["space"]["description"] = "ram, vram or cache: where the byte is";
    schemas["TTDFindLastResponse"]["properties"]["addr"]["type"] = "integer";
    schemas["TTDFindLastResponse"]["properties"]["addr"]["format"] = "uint16";
    schemas["TTDFindLastResponse"]["properties"]["addr"]["description"] = "The Z80 address accessed (space ram)";
    schemas["TTDFindLastResponse"]["properties"]["offset"]["type"] = "integer";
    schemas["TTDFindLastResponse"]["properties"]["offset"]["format"] = "uint32";
    schemas["TTDFindLastResponse"]["properties"]["offset"]["description"] =
        "The offset in the video / fast RAM (space vram / cache)";
    schemas["TTDFindLastResponse"]["properties"]["access"]["type"] = "string";
    schemas["TTDFindLastResponse"]["properties"]["t"]["type"] = "integer";
    schemas["TTDFindLastResponse"]["properties"]["t"]["format"] = "uint64";
    schemas["TTDFindLastResponse"]["properties"]["t"]["description"] = "all / changes_only / from_frame: the hit's machine time";
    schemas["TTDFindLastResponse"]["properties"]["old_value"]["type"] = "integer";
    schemas["TTDFindLastResponse"]["properties"]["old_value"]["nullable"] = true;
    schemas["TTDFindLastResponse"]["properties"]["old_value"]["description"] =
        "changes_only: the byte the write replaced; null when unknown";
    schemas["TTDFindLastResponse"]["properties"]["hits"]["type"] = "array";
    schemas["TTDFindLastResponse"]["properties"]["hits"]["description"] =
        "all: the matches newest first, each with frame, tinframe, t, pc, value, phys_page, access, space, addr / "
        "offset (and old_value with changes_only)";
    schemas["TTDFindLastResponse"]["properties"]["hits"]["items"]["type"] = "object";
    schemas["TTDFindLastResponse"]["properties"]["count"]["type"] = "integer";
    schemas["TTDFindLastResponse"]["properties"]["truncated"]["type"] = "boolean";
    schemas["TTDFindLastResponse"]["properties"]["truncated"]["description"] = "all: stopped at limit, older matches exist";
    schemas["TTDFindLastResponse"]["properties"]["next_before"]["type"] = "integer";
    schemas["TTDFindLastResponse"]["properties"]["next_before"]["format"] = "uint64";
    schemas["TTDFindLastResponse"]["properties"]["next_before"]["description"] = "truncated: pass it as before for the next page";
    schemas["TTDFindLastResponse"]["properties"]["blocked"]["type"] = "boolean";
    schemas["TTDFindLastResponse"]["properties"]["marker_frame"]["type"] = "integer";
    schemas["TTDFindLastResponse"]["properties"]["marker_frame"]["format"] = "uint64";
    schemas["TTDFindLastResponse"]["properties"]["marker_tinframe"]["type"] = "integer";
    schemas["TTDFindLastResponse"]["properties"]["marker_tinframe"]["format"] = "uint32";
    schemas["TTDFindLastResponse"]["properties"]["marker_kind"]["type"] = "string";
    schemas["TTDFindLastResponse"]["properties"]["marker_reason"]["type"] = "string";
    schemas["TTDFindLastResponse"]["properties"]["covered_from"]["type"] = "integer";
    schemas["TTDFindLastResponse"]["properties"]["covered_from"]["format"] = "uint64";
    schemas["TTDFindLastResponse"]["properties"]["covered_from"]["description"] =
        "Frame where the backward search ended: the match, a replay barrier, or the session start. Every instant in [covered_from, covered_to] was searched; nothing before covered_from was. Absent when the search was refused";
    schemas["TTDFindLastResponse"]["properties"]["covered_from_tinframe"]["type"] = "integer";
    schemas["TTDFindLastResponse"]["properties"]["covered_from_tinframe"]["format"] = "uint32";
    schemas["TTDFindLastResponse"]["properties"]["covered_to"]["type"] = "integer";
    schemas["TTDFindLastResponse"]["properties"]["covered_to"]["format"] = "uint64";
    schemas["TTDFindLastResponse"]["properties"]["covered_to"]["description"] = "Frame the search started from (its upper bound)";
    schemas["TTDFindLastResponse"]["properties"]["covered_to_tinframe"]["type"] = "integer";
    schemas["TTDFindLastResponse"]["properties"]["covered_to_tinframe"]["format"] = "uint32";

    // POST /ttd/step-instruction
    schemas["TTDStepInstructionRequest"]["type"] = "object";
    schemas["TTDStepInstructionRequest"]["description"] =
        "Request body for POST /ttd/step-instruction.";
    schemas["TTDStepInstructionRequest"]["properties"]["dir"]["type"] = "string";
    schemas["TTDStepInstructionRequest"]["properties"]["dir"]["enum"].append("back");
    schemas["TTDStepInstructionRequest"]["properties"]["dir"]["enum"].append("forward");
    schemas["TTDStepInstructionRequest"]["properties"]["dir"]["enum"].append("fwd");
    schemas["TTDStepInstructionRequest"]["properties"]["dir"]["default"] = "back";
    schemas["TTDStepInstructionRequest"]["properties"]["cpu"]["type"] = "string";
    schemas["TTDStepInstructionRequest"]["properties"]["cpu"]["enum"].append("main");
    schemas["TTDStepInstructionRequest"]["properties"]["cpu"]["enum"].append("gs");
    schemas["TTDStepInstructionRequest"]["properties"]["cpu"]["enum"].append("neogs");
    schemas["TTDStepInstructionRequest"]["properties"]["cpu"]["enum"].append("ms");
    schemas["TTDStepInstructionRequest"]["properties"]["cpu"]["enum"].append("multisound");
    schemas["TTDStepInstructionRequest"]["properties"]["cpu"]["description"] =
        "A sound card's CPU (gs-debugger design §8): the move is on its instructions, the main CPU follows by "
        "replay; the reply is a TTDCardMoveResponse. With it dir and count are taken.";
    schemas["TTDStepInstructionRequest"]["properties"]["count"]["type"] = "integer";
    schemas["TTDStepInstructionRequest"]["properties"]["count"]["format"] = "uint64";
    schemas["TTDStepInstructionRequest"]["properties"]["count"]["description"] =
        "With cpu: card instructions to step (default 1)";
    schemas["TTDStepInstructionRequest"]["properties"]["kind"]["type"] = "string";
    schemas["TTDStepInstructionRequest"]["properties"]["kind"]["enum"].append("in");
    schemas["TTDStepInstructionRequest"]["properties"]["kind"]["enum"].append("over");
    schemas["TTDStepInstructionRequest"]["properties"]["kind"]["enum"].append("out");
    schemas["TTDStepInstructionRequest"]["properties"]["kind"]["enum"].append("to");
    schemas["TTDStepInstructionRequest"]["properties"]["kind"]["default"] = "in";
    schemas["TTDStepInstructionRequest"]["properties"]["kind"]["description"] =
        "With cpu: over or out is the card's step over / step out through the history, found by replay as a live "
        "card step would go (forward only, no count; the card's breakpoints end it first; not ended in the history: "
        "the card goes to its end, history_end). to is the card's run to the cursor `pc` through the history (its "
        "next instruction there; its breakpoints end it first; not reached in the history or in max_frames frames: "
        "reached false, status no_hit, nothing moved). in (default) is the plain card instruction step";
    schemas["TTDStepInstructionRequest"]["properties"]["pc"]["oneOf"][0]["type"] = "integer";
    schemas["TTDStepInstructionRequest"]["properties"]["pc"]["oneOf"][1]["type"] = "string";
    schemas["TTDStepInstructionRequest"]["properties"]["pc"]["description"] =
        "With cpu and kind to: the cursor's address on the card, 0..65535 (decimal, \"0x..\", \"#..\" or \"$..\")";
    schemas["TTDStepInstructionRequest"]["properties"]["max_frames"]["type"] = "integer";
    schemas["TTDStepInstructionRequest"]["properties"]["max_frames"]["description"] =
        "With cpu and kind to: frames searched forward at most (default 1000); truncated in the reply when reached";

    schemas["TTDStepInstructionResponse"]["type"] = "object";
    schemas["TTDStepInstructionResponse"]["properties"]["check"]["$ref"] = "#/components/schemas/TTDCheck";
    schemas["TTDStepInstructionResponse"]["description"] =
        "Response from POST /ttd/step-instruction.";
    schemas["TTDStepInstructionResponse"]["properties"]["stepped"]["type"] = "boolean";
    schemas["TTDStepInstructionResponse"]["properties"]["dir"]["type"] = "string";
    schemas["TTDStepInstructionResponse"]["properties"]["frame"]["type"] = "integer";
    schemas["TTDStepInstructionResponse"]["properties"]["frame"]["format"] = "uint64";
    schemas["TTDStepInstructionResponse"]["properties"]["tinframe"]["type"] = "integer";
    schemas["TTDStepInstructionResponse"]["properties"]["tinframe"]["format"] = "uint32";

    // POST /ttd/reverse-step
    schemas["TTDReverseStepRequest"]["type"] = "object";
    schemas["TTDReverseStepRequest"]["description"] =
        "Request body for POST /ttd/reverse-step. Exactly one of count, "
        "tstates or scanlines must be specified.";
    schemas["TTDReverseStepRequest"]["properties"]["count"]["type"] = "integer";
    schemas["TTDReverseStepRequest"]["properties"]["count"]["format"] = "uint32";
    schemas["TTDReverseStepRequest"]["properties"]["count"]["description"] =
        "Number of instructions to step back (M1 boundaries).";
    schemas["TTDReverseStepRequest"]["properties"]["tstates"]["type"] = "integer";
    schemas["TTDReverseStepRequest"]["properties"]["tstates"]["format"] = "uint64";
    schemas["TTDReverseStepRequest"]["properties"]["tstates"]["description"] =
        "Number of T-states to step back (lands at nearest M1 <= target).";
    schemas["TTDReverseStepRequest"]["properties"]["scanlines"]["type"] = "integer";
    schemas["TTDReverseStepRequest"]["properties"]["scanlines"]["format"] = "uint32";
    schemas["TTDReverseStepRequest"]["properties"]["scanlines"]["description"] =
        "Number of scanlines to step back: the machine's t_line T-states each (lands at nearest M1 <= target).";
    schemas["TTDReverseStepRequest"]["properties"]["cpu"]["type"] = "string";
    schemas["TTDReverseStepRequest"]["properties"]["cpu"]["enum"].append("main");
    schemas["TTDReverseStepRequest"]["properties"]["cpu"]["enum"].append("gs");
    schemas["TTDReverseStepRequest"]["properties"]["cpu"]["enum"].append("neogs");
    schemas["TTDReverseStepRequest"]["properties"]["cpu"]["enum"].append("ms");
    schemas["TTDReverseStepRequest"]["properties"]["cpu"]["enum"].append("multisound");
    schemas["TTDReverseStepRequest"]["properties"]["cpu"]["description"] =
        "A sound card's CPU (gs-debugger design §8): the move is on its instructions, the main CPU follows by "
        "replay; the reply is a TTDCardMoveResponse. With it only count (card instructions back) is taken.";

    schemas["TTDReverseStepResponse"]["type"] = "object";
    schemas["TTDReverseStepResponse"]["properties"]["check"]["$ref"] = "#/components/schemas/TTDCheck";
    schemas["TTDReverseStepResponse"]["description"] =
        "Response from POST /ttd/reverse-step.";
    schemas["TTDReverseStepResponse"]["properties"]["reached"]["type"] = "boolean";
    schemas["TTDReverseStepResponse"]["properties"]["mode"]["type"] = "string";
    schemas["TTDReverseStepResponse"]["properties"]["mode"]["enum"].append("count");
    schemas["TTDReverseStepResponse"]["properties"]["mode"]["enum"].append("tstates");
    schemas["TTDReverseStepResponse"]["properties"]["mode"]["enum"].append("scanlines");
    schemas["TTDReverseStepResponse"]["properties"]["tstates"]["type"] = "integer";
    schemas["TTDReverseStepResponse"]["properties"]["tstates"]["description"] =
        "scanlines mode: the T-states the scanlines came to";
    schemas["TTDReverseStepResponse"]["properties"]["frame"]["type"] = "integer";
    schemas["TTDReverseStepResponse"]["properties"]["frame"]["format"] = "uint64";
    schemas["TTDReverseStepResponse"]["properties"]["tinframe"]["type"] = "integer";
    schemas["TTDReverseStepResponse"]["properties"]["tinframe"]["format"] = "uint32";

    // POST /ttd/reverse-step-over
    schemas["TTDReverseStepOverRequest"]["type"] = "object";
    schemas["TTDReverseStepOverRequest"]["description"] = "Request body of POST /ttd/reverse-step-over (optional)";
    schemas["TTDReverseStepOverRequest"]["properties"]["cpu"]["type"] = "string";
    for (const char* cpu : {"main", "gs", "neogs", "ms", "multisound"})
        schemas["TTDReverseStepOverRequest"]["properties"]["cpu"]["enum"].append(cpu);
    schemas["TTDReverseStepOverRequest"]["properties"]["cpu"]["description"] =
        "A sound card's CPU (gs-debugger design §8): the step over back is in its instructions, the main CPU follows "
        "by replay; the reply is a TTDCardMoveResponse with stepped, over_call, skipped, call_out_of_reach, pc and "
        "text beside it.";
    schemas["TTDReverseStepOverResponse"]["type"] = "object";
    schemas["TTDReverseStepOverResponse"]["description"] = "Response from POST /ttd/reverse-step-over.";
    schemas["TTDReverseStepOverResponse"]["properties"]["check"]["$ref"] = "#/components/schemas/TTDCheck";
    schemas["TTDReverseStepOverResponse"]["properties"]["stepped"]["type"] = "boolean";
    schemas["TTDReverseStepOverResponse"]["properties"]["stepped"]["description"] = "The machine went back (false: no earlier instruction)";
    schemas["TTDReverseStepOverResponse"]["properties"]["over_call"]["type"] = "boolean";
    schemas["TTDReverseStepOverResponse"]["properties"]["over_call"]["description"] =
        "The instruction before was a routine's return: the machine went back past the routine";
    schemas["TTDReverseStepOverResponse"]["properties"]["skipped"]["type"] = "integer";
    schemas["TTDReverseStepOverResponse"]["properties"]["skipped"]["description"] = "over_call: the routine's instructions passed over";
    schemas["TTDReverseStepOverResponse"]["properties"]["call_out_of_reach"]["type"] = "boolean";
    schemas["TTDReverseStepOverResponse"]["properties"]["call_out_of_reach"]["description"] =
        "The routine started before the history or behind a barrier: the machine stays on the return";
    schemas["TTDReverseStepOverResponse"]["properties"]["blocking_marker"]["type"] = "object";
    schemas["TTDReverseStepOverResponse"]["properties"]["blocking_marker"]["description"] = "The barrier that kept the routine's start out of reach";
    schemas["TTDReverseStepOverResponse"]["properties"]["pc"]["type"] = "integer";
    schemas["TTDReverseStepOverResponse"]["properties"]["frame"]["type"] = "integer";
    schemas["TTDReverseStepOverResponse"]["properties"]["frame"]["format"] = "uint64";
    schemas["TTDReverseStepOverResponse"]["properties"]["tinframe"]["type"] = "integer";
    schemas["TTDReverseStepOverResponse"]["properties"]["tinframe"]["format"] = "uint32";
    schemas["TTDReverseStepOverResponse"]["properties"]["text"]["type"] = "string";

    // POST /ttd/reverse-continue
    schemas["TTDReverseContinueRequest"]["type"] = "object";
    schemas["TTDReverseContinueRequest"]["description"] =
        "Request body for POST /ttd/reverse-continue.";
    schemas["TTDReverseContinueRequest"]["properties"]["pcs"]["type"] = "array";
    schemas["TTDReverseContinueRequest"]["properties"]["pcs"]["items"]["oneOf"][0]["type"] = "integer";
    schemas["TTDReverseContinueRequest"]["properties"]["pcs"]["items"]["oneOf"][0]["minimum"] = 0;
    schemas["TTDReverseContinueRequest"]["properties"]["pcs"]["items"]["oneOf"][0]["maximum"] = 65535;
    schemas["TTDReverseContinueRequest"]["properties"]["pcs"]["items"]["oneOf"][1]["type"] = "string";
    schemas["TTDReverseContinueRequest"]["properties"]["pcs"]["description"] =
        "Non-empty list of reverse breakpoint PCs (required on the main CPU; not taken with a card 'cpu', whose "
        "own breakpoints are the targets), 0..65535 each: a number, or a string "
        "(decimal, \"0x..\", \"#..\" or \"$..\"). A bad entry is a 400.";
    schemas["TTDReverseContinueRequest"]["properties"]["phys_page"]["oneOf"][0]["type"] = "integer";
    schemas["TTDReverseContinueRequest"]["properties"]["phys_page"]["oneOf"][0]["minimum"] = 0;
    schemas["TTDReverseContinueRequest"]["properties"]["phys_page"]["oneOf"][0]["maximum"] = 255;
    schemas["TTDReverseContinueRequest"]["properties"]["phys_page"]["oneOf"][1]["type"] = "string";
    schemas["TTDReverseContinueRequest"]["properties"]["phys_page"]["oneOf"][1]["enum"].append("rom");
    schemas["TTDReverseContinueRequest"]["properties"]["phys_page"]["description"] =
        "Only instructions run from this RAM page (or \"rom\"): one Z80 address on two banks is two searches";
    schemas["TTDReverseContinueRequest"]["properties"]["all"]["type"] = "boolean";
    schemas["TTDReverseContinueRequest"]["properties"]["all"]["description"] =
        "Every hit newest first (up to limit) in hits[]; the machine does not move";
    schemas["TTDReverseContinueRequest"]["properties"]["condition"]["type"] = "string";
    schemas["TTDReverseContinueRequest"]["properties"]["condition"]["description"] =
        "Only hits where this breakpoint condition holds at the instruction's start (the breakpoint condition "
        "language); x@prev is refused, HITS reads 0. A condition that does not compile: 400";
    schemas["TTDReverseContinueRequest"]["properties"]["limit"]["type"] = "integer";
    schemas["TTDReverseContinueRequest"]["properties"]["limit"]["minimum"] = 1;
    schemas["TTDReverseContinueRequest"]["properties"]["limit"]["maximum"] = 10000;
    schemas["TTDReverseContinueRequest"]["properties"]["limit"]["default"] = 100;
    schemas["TTDReverseContinueRequest"]["properties"]["before_frame"]["type"] = "integer";
    schemas["TTDReverseContinueRequest"]["properties"]["before_frame"]["format"] = "uint64";
    schemas["TTDReverseContinueRequest"]["properties"]["before_frame"]["description"] =
        "At or before this frame (+ before_tin) instead of strictly before the current position";
    schemas["TTDReverseContinueRequest"]["properties"]["before_tin"]["type"] = "integer";
    schemas["TTDReverseContinueRequest"]["properties"]["before_tin"]["format"] = "uint32";
    schemas["TTDReverseContinueRequest"]["properties"]["before_tin"]["description"] = "With before_frame only (400 alone)";
    schemas["TTDReverseContinueRequest"]["properties"]["before"]["type"] = "integer";
    schemas["TTDReverseContinueRequest"]["properties"]["before"]["format"] = "uint64";
    schemas["TTDReverseContinueRequest"]["properties"]["before"]["description"] =
        "At or before this machine time (a hit's t, or next_before)";
    schemas["TTDReverseContinueRequest"]["properties"]["from_frame"]["type"] = "integer";
    schemas["TTDReverseContinueRequest"]["properties"]["from_frame"]["format"] = "uint64";
    schemas["TTDReverseContinueRequest"]["properties"]["from_frame"]["description"] = "Do not look older than this frame's start";
    schemas["TTDReverseContinueRequest"]["properties"]["cpu"]["type"] = "string";
    schemas["TTDReverseContinueRequest"]["properties"]["cpu"]["enum"].append("main");
    schemas["TTDReverseContinueRequest"]["properties"]["cpu"]["enum"].append("gs");
    schemas["TTDReverseContinueRequest"]["properties"]["cpu"]["enum"].append("neogs");
    schemas["TTDReverseContinueRequest"]["properties"]["cpu"]["enum"].append("ms");
    schemas["TTDReverseContinueRequest"]["properties"]["cpu"]["enum"].append("multisound");
    schemas["TTDReverseContinueRequest"]["properties"]["cpu"]["description"] =
        "A sound card's CPU (gs-debugger design §8): the move is on its instructions, the main CPU follows by "
        "replay; the reply is a TTDCardMoveResponse. Back to the card's previous hit of its own breakpoints; with it only max_frames is taken (pcs is not needed).";
    schemas["TTDReverseContinueRequest"]["properties"]["max_frames"]["type"] = "integer";
    schemas["TTDReverseContinueRequest"]["properties"]["max_frames"]["format"] = "uint64";
    schemas["TTDReverseContinueRequest"]["properties"]["max_frames"]["description"] =
        "With cpu: frames searched back at most (default 1000); truncated in the reply when reached";

    schemas["TTDReverseContinueResponse"]["type"] = "object";
    schemas["TTDReverseContinueResponse"]["properties"]["check"]["$ref"] = "#/components/schemas/TTDCheck";
    schemas["TTDReverseContinueResponse"]["description"] =
        "Response from POST /ttd/reverse-continue. blocked_by_marker is present only when a replay barrier "
        "(marker) was met; matched is then false if it stopped the search before a match.";
    schemas["TTDReverseContinueResponse"]["properties"]["matched"]["type"] = "boolean";
    schemas["TTDReverseContinueResponse"]["properties"]["pc"]["type"] = "integer";
    schemas["TTDReverseContinueResponse"]["properties"]["pc"]["format"] = "uint16";
    schemas["TTDReverseContinueResponse"]["properties"]["frame"]["type"] = "integer";
    schemas["TTDReverseContinueResponse"]["properties"]["frame"]["format"] = "uint64";
    schemas["TTDReverseContinueResponse"]["properties"]["tinframe"]["type"] = "integer";
    schemas["TTDReverseContinueResponse"]["properties"]["tinframe"]["format"] = "uint32";
    schemas["TTDReverseContinueResponse"]["properties"]["t"]["type"] = "integer";
    schemas["TTDReverseContinueResponse"]["properties"]["t"]["format"] = "uint64";
    schemas["TTDReverseContinueResponse"]["properties"]["t"]["description"] = "The hit's machine time (single mode)";
    schemas["TTDReverseContinueResponse"]["properties"]["phys_page"]["description"] =
        "The page the hit ran from: 0..255, or \"rom\"";
    schemas["TTDReverseContinueResponse"]["properties"]["hits"]["type"] = "array";
    schemas["TTDReverseContinueResponse"]["properties"]["hits"]["description"] =
        "all: the hits newest first, each {frame, tinframe, t, pc, phys_page}";
    schemas["TTDReverseContinueResponse"]["properties"]["hits"]["items"]["type"] = "object";
    schemas["TTDReverseContinueResponse"]["properties"]["count"]["type"] = "integer";
    schemas["TTDReverseContinueResponse"]["properties"]["truncated"]["type"] = "boolean";
    schemas["TTDReverseContinueResponse"]["properties"]["next_before"]["type"] = "integer";
    schemas["TTDReverseContinueResponse"]["properties"]["next_before"]["format"] = "uint64";
    schemas["TTDReverseContinueResponse"]["properties"]["next_before"]["description"] =
        "truncated: pass it as before for the next page";
    schemas["TTDReverseContinueResponse"]["properties"]["blocked_by_marker"]["$ref"] =
        "#/components/schemas/TTDMarker";
    schemas["TTDReverseContinueResponse"]["properties"]["covered_from"]["type"] = "integer";
    schemas["TTDReverseContinueResponse"]["properties"]["covered_from"]["format"] = "uint64";
    schemas["TTDReverseContinueResponse"]["properties"]["covered_from"]["description"] =
        "Frame where the backward search ended: the match, a replay barrier, or the session start. Every instant in [covered_from, covered_to] was searched; nothing before covered_from was. Absent when the search was refused";
    schemas["TTDReverseContinueResponse"]["properties"]["covered_from_tinframe"]["type"] = "integer";
    schemas["TTDReverseContinueResponse"]["properties"]["covered_from_tinframe"]["format"] = "uint32";
    schemas["TTDReverseContinueResponse"]["properties"]["covered_to"]["type"] = "integer";
    schemas["TTDReverseContinueResponse"]["properties"]["covered_to"]["format"] = "uint64";
    schemas["TTDReverseContinueResponse"]["properties"]["covered_to"]["description"] = "Frame the search started from (its upper bound)";
    schemas["TTDReverseContinueResponse"]["properties"]["covered_to_tinframe"]["type"] = "integer";
    schemas["TTDReverseContinueResponse"]["properties"]["covered_to_tinframe"]["format"] = "uint32";
