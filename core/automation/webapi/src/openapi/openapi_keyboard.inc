    // Keyboard Injection endpoints
    auto addKeyboardIdParam = [&](const std::string& path, const std::string& method) {
        paths[path][method]["parameters"][0]["name"] = "id";
        paths[path][method]["parameters"][0]["in"] = "path";
        paths[path][method]["parameters"][0]["required"] = true;
        paths[path][method]["parameters"][0]["schema"]["type"] = "string";
        paths[path][method]["tags"].append("Keyboard Injection");
    };

    // POST /api/v1/emulator/{id}/keyboard/tap
    addKeyboardIdParam("/api/v1/emulator/{id}/keyboard/tap", "post");
    paths["/api/v1/emulator/{id}/keyboard/tap"]["post"]["summary"] = "Tap a single key";
    paths["/api/v1/emulator/{id}/keyboard/tap"]["post"]["requestBody"]["content"]["application/json"]["schema"]
         ["properties"]["key"]["type"] = "string";
    paths["/api/v1/emulator/{id}/keyboard/tap"]["post"]["requestBody"]["content"]["application/json"]["schema"]
         ["properties"]["frames"]["type"] = "integer";
    paths["/api/v1/emulator/{id}/keyboard/tap"]["post"]["responses"]["200"]["description"] = "Key tapped";
    paths["/api/v1/emulator/{id}/keyboard/tap"]["post"]["requestBody"]["content"]["application/json"]["schema"]
         ["properties"]["count"]["type"] = "integer";
    paths["/api/v1/emulator/{id}/keyboard/tap"]["post"]["requestBody"]["content"]["application/json"]["schema"]
         ["properties"]["count"]["description"] = "Taps in a row, 1..100 (default 1): a menu cursor moved N rows in one call";
    paths["/api/v1/emulator/{id}/keyboard/tap"]["post"]["requestBody"]["content"]["application/json"]["schema"]
         ["properties"]["gap_frames"]["type"] = "integer";
    paths["/api/v1/emulator/{id}/keyboard/tap"]["post"]["requestBody"]["content"]["application/json"]["schema"]
         ["properties"]["gap_frames"]["description"] =
        "Frames to wait after each release before the next tap (default 0). A press of the same key always waits until it "
        "stayed released 5 frames (the ROM's KSTATE takes it as a new key only then); a program with a slower keyboard "
        "scan may need more";
    paths["/api/v1/emulator/{id}/keyboard/tap"]["post"]["responses"]["400"]["description"] = "Unknown key, or count / gap_frames out of range";

    // POST /api/v1/emulator/{id}/keyboard/combo
    addKeyboardIdParam("/api/v1/emulator/{id}/keyboard/combo", "post");
    paths["/api/v1/emulator/{id}/keyboard/combo"]["post"]["summary"] = "Tap a key combo";
    paths["/api/v1/emulator/{id}/keyboard/combo"]["post"]["description"] =
        "Each name in 'keys' may be a ZX matrix key or a physical PC key with no ZX "
        "equivalent at all (e.g. 'f12', 'rshift'), mixed freely - needed for host-level "
        "combos such as TS-Conf's BIOS Setup entry, Right Shift + F12 ({\"keys\": [\"rshift\", \"f12\"]}). "
        "An item may hold several names joined with '+' (\"w+o\"); tap / press / release take such a chord as 'key' too.";
    paths["/api/v1/emulator/{id}/keyboard/combo"]["post"]["requestBody"]["content"]["application/json"]["schema"]
         ["properties"]["keys"]["type"] = "array";
    paths["/api/v1/emulator/{id}/keyboard/combo"]["post"]["requestBody"]["content"]["application/json"]["schema"]
         ["properties"]["keys"]["items"]["type"] = "string";
    paths["/api/v1/emulator/{id}/keyboard/combo"]["post"]["requestBody"]["content"]["application/json"]["schema"]
         ["properties"]["frames"]["type"] = "integer";
    paths["/api/v1/emulator/{id}/keyboard/combo"]["post"]["responses"]["200"]["description"] = "Combo tapped";
    paths["/api/v1/emulator/{id}/keyboard/combo"]["post"]["requestBody"]["content"]["application/json"]["schema"]
         ["properties"]["count"]["type"] = "integer";
    paths["/api/v1/emulator/{id}/keyboard/combo"]["post"]["requestBody"]["content"]["application/json"]["schema"]
         ["properties"]["count"]["description"] = "Taps in a row, 1..100 (default 1): a menu cursor moved N rows in one call";
    paths["/api/v1/emulator/{id}/keyboard/combo"]["post"]["requestBody"]["content"]["application/json"]["schema"]
         ["properties"]["gap_frames"]["type"] = "integer";
    paths["/api/v1/emulator/{id}/keyboard/combo"]["post"]["requestBody"]["content"]["application/json"]["schema"]
         ["properties"]["gap_frames"]["description"] =
        "Frames to wait after each release before the next tap (default 0). A press of the same key always waits until it "
        "stayed released 5 frames (the ROM's KSTATE takes it as a new key only then); a program with a slower keyboard "
        "scan may need more";
    paths["/api/v1/emulator/{id}/keyboard/combo"]["post"]["responses"]["400"]["description"] = "Unknown key, or count / gap_frames out of range";

    // POST /api/v1/emulator/{id}/keyboard/schedule
    addKeyboardIdParam("/api/v1/emulator/{id}/keyboard/schedule", "post");
    {
        Json::Value& op = paths["/api/v1/emulator/{id}/keyboard/schedule"]["post"];
        op["summary"] = "Queue timed keys for the frames that run next";
        op["description"] =
            "Items F:KEY[+KEY...][*H]: the key(s) pressed F frames from the start of the schedule and held H frames "
            "(default 2), e.g. \"10:p*20, 40:o*30, 80:caps+1\". The frames that run next play it: run_frames, "
            "run_until, resume. Keys queued before go first; a press may wait a few frames for the ROM's key rules "
            "(a repeated key 5 frames released, two KSTATE slots). A bad item queues nothing. Gates wait for the machine "
            "instead of a frame number, checked at every frame end, and the items after a gate count their frames from "
            "the frame end where it opened: if(COND) a frame-end condition (the breakpoint condition language: "
            "W(x), PW(page, offset), registers, labels), bp(ID)#N N more hits of breakpoint ID (default 1; a counting "
            "one, stop false, is 'the PC got there the N-th time'). E.g. \"if(PW(5,#100)==3), 0:space*4, 30:enter\". "
            "A gate never met waits until the schedule is dropped (release_all, the end of run_until).";
        Json::Value& keys = op["requestBody"]["content"]["application/json"]["schema"]["properties"]["keys"];
        keys["oneOf"][0]["type"] = "string";
        keys["oneOf"][1]["type"] = "array";
        keys["oneOf"][1]["items"]["type"] = "string";
        op["responses"]["200"]["description"] = "Queued";
        op["responses"]["400"]["description"] = "A bad item (named), nothing queued";
    }

    // POST /api/v1/emulator/{id}/keyboard/type
    addKeyboardIdParam("/api/v1/emulator/{id}/keyboard/type", "post");
    paths["/api/v1/emulator/{id}/keyboard/type"]["post"]["summary"] = "Type text sequence";
    paths["/api/v1/emulator/{id}/keyboard/type"]["post"]["requestBody"]["content"]["application/json"]["schema"]
         ["properties"]["text"]["type"] = "string";
    paths["/api/v1/emulator/{id}/keyboard/type"]["post"]["requestBody"]["content"]["application/json"]["schema"]
         ["properties"]["delay_frames"]["type"] = "integer";
    paths["/api/v1/emulator/{id}/keyboard/type"]["post"]["requestBody"]["content"]["application/json"]["schema"]
         ["properties"]["tokenized"]["type"] = "boolean";
    paths["/api/v1/emulator/{id}/keyboard/type"]["post"]["responses"]["200"]["description"] = "Text queued";
    paths["/api/v1/emulator/{id}/keyboard/type"]["post"]["description"] =
        "Without tokenized: the text's keys are queued (capitals with CAPS SHIFT, symbols with SYMBOL SHIFT; '\\n', "
        "'\\r' and \"\\r\\n\" press ENTER once). A character no key types refuses the whole text.";
    paths["/api/v1/emulator/{id}/keyboard/type"]["post"]["responses"]["400"]["description"] =
        "Missing text, or characters no key types (untypeable: their codes as #XX); nothing was typed";

    // POST /api/v1/emulator/{id}/keyboard/macro
    addKeyboardIdParam("/api/v1/emulator/{id}/keyboard/macro", "post");
    paths["/api/v1/emulator/{id}/keyboard/macro"]["post"]["summary"] = "Execute predefined macro";
    paths["/api/v1/emulator/{id}/keyboard/macro"]["post"]["requestBody"]["content"]["application/json"]["schema"]
         ["properties"]["name"]["type"] = "string";
    paths["/api/v1/emulator/{id}/keyboard/macro"]["post"]["responses"]["200"]["description"] = "Macro queued";

    // POST /api/v1/emulator/{id}/keyboard/release_all
    addKeyboardIdParam("/api/v1/emulator/{id}/keyboard/release_all", "post");
    paths["/api/v1/emulator/{id}/keyboard/release_all"]["post"]["summary"] = "Release all keys";
    paths["/api/v1/emulator/{id}/keyboard/release_all"]["post"]["description"] =
        "Releases every key (the whole matrix) and drops a queued key sequence - a schedule, typed text, taps - that "
        "would press keys again in the next run. A reset asked for by a client and a snapshot load drop a queued sequence too.";
    paths["/api/v1/emulator/{id}/keyboard/release_all"]["post"]["responses"]["200"]["description"] =
        "All keys released: {success, sequence_dropped (a queued sequence went too), message}";

    // GET /api/v1/emulator/{id}/keyboard/status
    addKeyboardIdParam("/api/v1/emulator/{id}/keyboard/status", "get");
    paths["/api/v1/emulator/{id}/keyboard/status"]["get"]["summary"] = "Get keyboard status";
    paths["/api/v1/emulator/{id}/keyboard/status"]["get"]["responses"]["200"]["description"] =
        "Keyboard status: sequence_running, host_route (as set) and host_route_effective (AUTO resolved), ps2_controller, "
        "keyboard_controller (the controller's name when it has one: Profi \"PROFI-XT firmware 1.27\" / \"PROFI-XT table\"; "
        "empty otherwise)";

    // POST /api/v1/emulator/{id}/keyboard/route
    addKeyboardIdParam("/api/v1/emulator/{id}/keyboard/route", "post");
    paths["/api/v1/emulator/{id}/keyboard/route"]["post"]["summary"] = "Route the host keyboard";
    paths["/api/v1/emulator/{id}/keyboard/route"]["post"]["tags"].append("Keyboard Injection");
    paths["/api/v1/emulator/{id}/keyboard/route"]["post"]["description"] =
        "Where host and injected keys go: \"matrix\" (the ZX keyboard matrix), \"ps2\" (the PS/2 keyboard "
        "controller: ZX-Evo AVR, ATM Turbo 2+ keyboard controller), \"both\", or \"auto\" (both where a PS/2 "
        "controller exists, the matrix elsewhere; [INPUT] HostKeyboard= in the machine INI). A controller that takes "
        "the matrix's place - the Profi PROFI-XT on X9 - gets AUTO alone (ps2). Injected ZX keys reach "
        "the PS/2 side as the PC keys they stand for (PROFI-XT: Caps Shift = Ctrl, Symbol Shift = Shift; F1-F10, "
        "Home, End, PgUp, PgDn, Ins, Del are the letter + EXT keys). Refused (409) while a TTD recording runs.";
    paths["/api/v1/emulator/{id}/keyboard/route"]["post"]["requestBody"]["content"]["application/json"]["schema"]["type"] = "object";
    paths["/api/v1/emulator/{id}/keyboard/route"]["post"]["requestBody"]["content"]["application/json"]["schema"]["properties"]["route"]["type"] = "string";
    paths["/api/v1/emulator/{id}/keyboard/route"]["post"]["responses"]["200"]["description"] = "The route in force";
    paths["/api/v1/emulator/{id}/keyboard/route"]["post"]["responses"]["400"]["description"] = "Unknown route";
    paths["/api/v1/emulator/{id}/keyboard/route"]["post"]["responses"]["409"]["description"] = "A TTD recording runs";

    // GET /api/v1/emulator/{id}/keyboard/keys
    addKeyboardIdParam("/api/v1/emulator/{id}/keyboard/keys", "get");
    paths["/api/v1/emulator/{id}/keyboard/keys"]["get"]["summary"] = "List valid keys";
    paths["/api/v1/emulator/{id}/keyboard/keys"]["get"]["responses"]["200"]["description"] = "Validated key names";


    // POST /api/v1/emulator/{id}/keyboard/press - Press and hold a key
    paths["/api/v1/emulator/{id}/keyboard/press"]["post"]["summary"] = "Press and hold a key";
    paths["/api/v1/emulator/{id}/keyboard/press"]["post"]["tags"].append("Keyboard Injection");
    paths["/api/v1/emulator/{id}/keyboard/press"]["post"]["description"] =
        "Press and hold a key in the keyboard matrix (stays pressed until released).";
    paths["/api/v1/emulator/{id}/keyboard/press"]["post"]["parameters"][0]["name"] = "id";
    paths["/api/v1/emulator/{id}/keyboard/press"]["post"]["parameters"][0]["in"] = "path";
    paths["/api/v1/emulator/{id}/keyboard/press"]["post"]["parameters"][0]["required"] = true;
    paths["/api/v1/emulator/{id}/keyboard/press"]["post"]["parameters"][0]["schema"]["type"] = "string";
    paths["/api/v1/emulator/{id}/keyboard/press"]["post"]["requestBody"]["required"] = true;
    paths["/api/v1/emulator/{id}/keyboard/press"]["post"]["requestBody"]["content"]["application/json"]["schema"]
         ["properties"]["key"]["type"] = "string";
    paths["/api/v1/emulator/{id}/keyboard/press"]["post"]["requestBody"]["content"]["application/json"]["schema"]
         ["properties"]["key"]["description"] = "Key name (e.g., 'a', 'enter', 'cs'), or a physical PC key name for a PS/2 machine such as the ZX-Evo or the Profi with its PROFI-XT controller ('f1', 'home', 'esc', 'pc.up'); keys held together are joined with '+' ('w+o')";
    paths["/api/v1/emulator/{id}/keyboard/press"]["post"]["responses"]["200"]["description"] = "Key pressed";
    paths["/api/v1/emulator/{id}/keyboard/press"]["post"]["responses"]["400"]["description"] = "Invalid key name";
    paths["/api/v1/emulator/{id}/keyboard/press"]["post"]["responses"]["404"]["description"] = "Emulator not found";

    // POST /api/v1/emulator/{id}/keyboard/release - Release a held key
    paths["/api/v1/emulator/{id}/keyboard/release"]["post"]["summary"] = "Release a held key";
    paths["/api/v1/emulator/{id}/keyboard/release"]["post"]["tags"].append("Keyboard Injection");
    paths["/api/v1/emulator/{id}/keyboard/release"]["post"]["description"] =
        "Release a previously pressed key from the keyboard matrix.";
    paths["/api/v1/emulator/{id}/keyboard/release"]["post"]["parameters"][0]["name"] = "id";
    paths["/api/v1/emulator/{id}/keyboard/release"]["post"]["parameters"][0]["in"] = "path";
    paths["/api/v1/emulator/{id}/keyboard/release"]["post"]["parameters"][0]["required"] = true;
    paths["/api/v1/emulator/{id}/keyboard/release"]["post"]["parameters"][0]["schema"]["type"] = "string";
    paths["/api/v1/emulator/{id}/keyboard/release"]["post"]["requestBody"]["required"] = true;
    paths["/api/v1/emulator/{id}/keyboard/release"]["post"]["requestBody"]["content"]["application/json"]["schema"]
         ["properties"]["key"]["type"] = "string";
    paths["/api/v1/emulator/{id}/keyboard/release"]["post"]["requestBody"]["content"]["application/json"]["schema"]
         ["properties"]["key"]["description"] = "Key name to release (ZX or PC key name), or the keys of a chord joined with '+' ('w+o')";
    paths["/api/v1/emulator/{id}/keyboard/release"]["post"]["responses"]["200"]["description"] = "Key released";
    paths["/api/v1/emulator/{id}/keyboard/release"]["post"]["responses"]["400"]["description"] = "Invalid key name";
    paths["/api/v1/emulator/{id}/keyboard/release"]["post"]["responses"]["404"]["description"] = "Emulator not found";

    // POST /api/v1/emulator/{id}/keyboard/set - The complete held-key state in one call
    addKeyboardIdParam("/api/v1/emulator/{id}/keyboard/set", "post");
    paths["/api/v1/emulator/{id}/keyboard/set"]["post"]["summary"] = "Set the complete held-key state";
    paths["/api/v1/emulator/{id}/keyboard/set"]["post"]["description"] =
        "Holds exactly the keys given and releases every other injected key (the keys of press, of a chord and of a "
        "tap in progress; a pending tap / type sequence is dropped), in one call: a game's control state per step "
        "without a press and a release per key. A key that is already held stays down with no release in between. "
        "An empty list releases every injected key. Every name is checked first: an unknown name is a 400 and "
        "nothing changes.";
    paths["/api/v1/emulator/{id}/keyboard/set"]["post"]["requestBody"]["required"] = true;
    paths["/api/v1/emulator/{id}/keyboard/set"]["post"]["requestBody"]["content"]["application/json"]["schema"]["type"] = "object";
    paths["/api/v1/emulator/{id}/keyboard/set"]["post"]["requestBody"]["content"]["application/json"]["schema"]["properties"]["keys"]["description"] =
        "The keys to hold: a list of key names ([\"w\", \"o\"]; an item may be a chord \"caps+1\"; [] releases "
        "all), or one text with the names joined by '+' (\"w+o\"; \"\" or \"none\" releases all). ZX key names "
        "and PC key names (GET /keyboard/keys)";
    paths["/api/v1/emulator/{id}/keyboard/set"]["post"]["requestBody"]["content"]["application/json"]["schema"]["required"].append("keys");
    paths["/api/v1/emulator/{id}/keyboard/set"]["post"]["responses"]["200"]["description"] =
        "{success, keys: the names now held, count, message}";
    paths["/api/v1/emulator/{id}/keyboard/set"]["post"]["responses"]["400"]["description"] =
        "'keys' missing or not names, or an unknown key name (nothing changed)";
    paths["/api/v1/emulator/{id}/keyboard/set"]["post"]["responses"]["404"]["description"] = "Emulator not found";
    paths["/api/v1/emulator/{id}/keyboard/set"]["post"]["responses"]["409"]["description"] =
        "A TTD replay or an RZX playback drives the input";

    // POST /api/v1/emulator/{id}/keyboard/abort - Abort pending keyboard operations
    paths["/api/v1/emulator/{id}/keyboard/abort"]["post"]["summary"] = "Abort pending keyboard operations";
    paths["/api/v1/emulator/{id}/keyboard/abort"]["post"]["tags"].append("Keyboard Injection");
    paths["/api/v1/emulator/{id}/keyboard/abort"]["post"]["description"] =
        "Cancel all pending keyboard injection operations (type, macro sequences).";
    paths["/api/v1/emulator/{id}/keyboard/abort"]["post"]["parameters"][0]["name"] = "id";
    paths["/api/v1/emulator/{id}/keyboard/abort"]["post"]["parameters"][0]["in"] = "path";
    paths["/api/v1/emulator/{id}/keyboard/abort"]["post"]["parameters"][0]["required"] = true;
    paths["/api/v1/emulator/{id}/keyboard/abort"]["post"]["parameters"][0]["schema"]["type"] = "string";
    paths["/api/v1/emulator/{id}/keyboard/abort"]["post"]["responses"]["200"]["description"] = "Pending operations aborted";
    paths["/api/v1/emulator/{id}/keyboard/abort"]["post"]["responses"]["404"]["description"] = "Emulator not found";

