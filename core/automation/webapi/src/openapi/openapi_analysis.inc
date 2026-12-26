    // Analysis & Instrumentation endpoints (beam, screen digest, frame cost)
    paths["/api/v1/emulator/{id}/video/beam"]["get"]["summary"] = "Beam (raster) position";
    paths["/api/v1/emulator/{id}/video/beam"]["get"]["tags"].append("Screen State");
    paths["/api/v1/emulator/{id}/video/beam"]["get"]["description"] =
        "Current raster beam position (dot/line/zone, t-states into the frame) plus "
        "frame timing constants from the machine model. layers[] names the layer pixel under the beam "
        "(id, x, x_end, y) in the mode's own coordinates (see /video/layout, /video/pixel).";
    paths["/api/v1/emulator/{id}/video/beam"]["get"]["parameters"][0]["name"] = "id";
    paths["/api/v1/emulator/{id}/video/beam"]["get"]["parameters"][0]["in"] = "path";
    paths["/api/v1/emulator/{id}/video/beam"]["get"]["parameters"][0]["required"] = true;
    paths["/api/v1/emulator/{id}/video/beam"]["get"]["parameters"][0]["schema"]["type"] = "string";
    paths["/api/v1/emulator/{id}/video/beam"]["get"]["responses"]["200"]["description"] =
        "Beam position + frame timing";

    paths["/api/v1/emulator/{id}/state/screen/overscan"]["put"]["summary"] = "Pentagon overscan on / off";
    paths["/api/v1/emulator/{id}/state/screen/overscan"]["put"]["tags"].append("Screen State");
    paths["/api/v1/emulator/{id}/state/screen/overscan"]["put"]["description"] =
        "Switches the Pentagon's 384x304 overscan frame on or off (the GUI's View > Overscan) and sets the viewport "
        "that crops it: symmetric (default when on), standard, screen_only or full. Other machines answer 409. "
        "The answer names the video mode, the framebuffer and the displayed (cropped) size.";
    paths["/api/v1/emulator/{id}/state/screen/overscan"]["put"]["parameters"][0]["name"] = "id";
    paths["/api/v1/emulator/{id}/state/screen/overscan"]["put"]["parameters"][0]["in"] = "path";
    paths["/api/v1/emulator/{id}/state/screen/overscan"]["put"]["parameters"][0]["required"] = true;
    paths["/api/v1/emulator/{id}/state/screen/overscan"]["put"]["parameters"][0]["schema"]["type"] = "string";
    paths["/api/v1/emulator/{id}/state/screen/overscan"]["put"]["responses"]["200"]["description"] =
        "overscan, changed, video_mode, framebuffer, display, viewport";

    paths["/api/v1/emulator/{id}/state/screen/digest"]["get"]["summary"] = "Screen content digest";
    paths["/api/v1/emulator/{id}/state/screen/digest"]["get"]["tags"].append("Screen State");
    paths["/api/v1/emulator/{id}/state/screen/digest"]["get"]["description"] =
        "Deterministic hash of the VRAM backing banks (change detection). Pass "
        "banks=5,7 to select physical RAM pages (default: model-dependent), or "
        "mode=active to hash the surface the CURRENT video mode actually displays "
        "(ATM hardware modes follow the 7FFD-selected bit-plane pair; response "
        "carries an active_surface block with the resolved video_mode and pages). "
        "start/end override both with an explicit Z80 range.";
    paths["/api/v1/emulator/{id}/state/screen/digest"]["get"]["parameters"][0]["name"] = "id";
    paths["/api/v1/emulator/{id}/state/screen/digest"]["get"]["parameters"][0]["in"] = "path";
    paths["/api/v1/emulator/{id}/state/screen/digest"]["get"]["parameters"][0]["required"] = true;
    paths["/api/v1/emulator/{id}/state/screen/digest"]["get"]["parameters"][0]["schema"]["type"] = "string";
    paths["/api/v1/emulator/{id}/state/screen/digest"]["get"]["parameters"][1]["name"] = "banks";
    paths["/api/v1/emulator/{id}/state/screen/digest"]["get"]["parameters"][1]["in"] = "query";
    paths["/api/v1/emulator/{id}/state/screen/digest"]["get"]["parameters"][1]["required"] = false;
    paths["/api/v1/emulator/{id}/state/screen/digest"]["get"]["parameters"][1]["schema"]["type"] = "string";
    paths["/api/v1/emulator/{id}/state/screen/digest"]["get"]["parameters"][2]["name"] = "mode";
    paths["/api/v1/emulator/{id}/state/screen/digest"]["get"]["parameters"][2]["in"] = "query";
    paths["/api/v1/emulator/{id}/state/screen/digest"]["get"]["parameters"][2]["required"] = false;
    paths["/api/v1/emulator/{id}/state/screen/digest"]["get"]["parameters"][2]["schema"]["type"] = "string";
    paths["/api/v1/emulator/{id}/state/screen/digest"]["get"]["parameters"][2]["schema"]["enum"].append("default");
    paths["/api/v1/emulator/{id}/state/screen/digest"]["get"]["parameters"][2]["schema"]["enum"].append("active");
    paths["/api/v1/emulator/{id}/state/screen/digest"]["get"]["responses"]["200"]["description"] =
        "Digest (hash, banks, byte count; active_surface when mode=active)";

    paths["/api/v1/emulator/{id}/frame_cost"]["get"]["summary"] = "Work-vs-idle t-states per frame";
    paths["/api/v1/emulator/{id}/frame_cost"]["get"]["tags"].append("Profiler Commands");
    paths["/api/v1/emulator/{id}/frame_cost"]["get"]["description"] =
        "Per-frame accounting of active vs halted t-states (HALT bus time is rolled "
        "up per frame). Useful to quantify demo/game CPU load without a full profiler run. frame_tstates is the "
        "budget at the current CPU clock (cpu_hz); frame_seconds is the frame's length in time (the base clock's "
        "T-states of a frame / base_cpu_hz), whatever turbo the CPU runs at.";
    paths["/api/v1/emulator/{id}/frame_cost"]["get"]["parameters"][0]["name"] = "id";
    paths["/api/v1/emulator/{id}/frame_cost"]["get"]["parameters"][0]["in"] = "path";
    paths["/api/v1/emulator/{id}/frame_cost"]["get"]["parameters"][0]["required"] = true;
    paths["/api/v1/emulator/{id}/frame_cost"]["get"]["parameters"][0]["schema"]["type"] = "string";
    paths["/api/v1/emulator/{id}/frame_cost"]["get"]["responses"]["200"]["description"] =
        "Frame cost counters (tstates_active/halted, frame budget)";
