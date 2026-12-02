    // Assembly & Listing endpoints (in-process assembler + sjasmplus .lst source mapping)
    paths["/api/v1/emulator/{id}/assemble"]["post"]["summary"] = "Assemble Z80 source to bytes";
    paths["/api/v1/emulator/{id}/assemble"]["post"]["tags"].append("Debug Commands");
    paths["/api/v1/emulator/{id}/assemble"]["post"]["description"] =
        "Two-pass Z80 assembler with labels and $/0x literals. Optionally writes the "
        "result into emulator memory and returns the assembled bytes plus listing.";
    paths["/api/v1/emulator/{id}/assemble"]["post"]["parameters"][0]["name"] = "id";
    paths["/api/v1/emulator/{id}/assemble"]["post"]["parameters"][0]["in"] = "path";
    paths["/api/v1/emulator/{id}/assemble"]["post"]["parameters"][0]["required"] = true;
    paths["/api/v1/emulator/{id}/assemble"]["post"]["parameters"][0]["schema"]["type"] = "string";
    paths["/api/v1/emulator/{id}/assemble"]["post"]["requestBody"]["content"]["application/json"]["schema"]
        ["properties"]["code"]["type"] = "string";
    paths["/api/v1/emulator/{id}/assemble"]["post"]["requestBody"]["content"]["application/json"]["schema"]
        ["properties"]["address"]["type"] = "integer";
    paths["/api/v1/emulator/{id}/assemble"]["post"]["requestBody"]["content"]["application/json"]["schema"]
        ["properties"]["write"]["type"] = "boolean";
    paths["/api/v1/emulator/{id}/assemble"]["post"]["requestBody"]["content"]["application/json"]["schema"]
        ["properties"]["cpu"]["type"] = "string";
    paths["/api/v1/emulator/{id}/assemble"]["post"]["requestBody"]["content"]["application/json"]["schema"]
        ["properties"]["cpu"]["description"] =
        "main (default), gs or ms: whose view the write goes to (a card CPU: CpuView::Write, its ROM windows keep "
        "their bytes). 404 code cpu_unavailable for a card CPU that is not there";
    paths["/api/v1/emulator/{id}/assemble"]["post"]["responses"]["200"]["description"] =
        "Assembly result (status/size/written/bytes/listing, cpu); status=error carries message + line";
    paths["/api/v1/emulator/{id}/assemble"]["post"]["responses"]["409"]["description"] =
        "The write was refused (code refused)";

    paths["/api/v1/emulator/{id}/listing/load"]["post"]["summary"] = "Load sjasmplus debug info (.lst or .sld)";
    paths["/api/v1/emulator/{id}/listing/load"]["post"]["tags"].append("Debug Commands");
    paths["/api/v1/emulator/{id}/listing/load"]["description"] =
        "Read an sjasmplus listing (--lst) or SLD (--sld) into source-line mappings for source-level stepping; the "
        "other file of the build beside it (game.sld + game.lst) is read too and merged: SLD gives pages, columns and "
        "macro origin, the listing the bytes. With pages, lines are found by the page mapped at an address; with "
        "bytes, memory is checked against the build (stale lines). It replaces a previously loaded listing. Its labels join the label manager as the "
        "symbol set listing:<path> and come back in labels[].";
    paths["/api/v1/emulator/{id}/listing/load"]["post"]["parameters"][0]["name"] = "id";
    paths["/api/v1/emulator/{id}/listing/load"]["post"]["parameters"][0]["in"] = "path";
    paths["/api/v1/emulator/{id}/listing/load"]["post"]["parameters"][0]["required"] = true;
    paths["/api/v1/emulator/{id}/listing/load"]["post"]["parameters"][0]["schema"]["type"] = "string";
    paths["/api/v1/emulator/{id}/listing/load"]["post"]["requestBody"]["content"]["application/json"]["schema"]
        ["properties"]["path"]["type"] = "string";
    paths["/api/v1/emulator/{id}/listing/load"]["post"]["requestBody"]["content"]["application/json"]["schema"]
        ["properties"]["clear"]["type"] = "boolean";
    paths["/api/v1/emulator/{id}/listing/load"]["post"]["responses"]["200"]["description"] =
        "Listing loaded: files[], sld, listing, device {page_size, page_count}, line/address range statistics, "
        "main_file (the file line numbers refer to), check {matching, differing, unmapped, unchecked}, "
        "labels[] {name, value, kind code|data|const, line, file}";

    paths["/api/v1/emulator/{id}/listing/status"]["get"]["summary"] = "Loaded debug info and its bytes vs memory";
    paths["/api/v1/emulator/{id}/listing/status"]["get"]["tags"].append("Debug Commands");
    paths["/api/v1/emulator/{id}/listing/status"]["get"]["description"] =
        "What is loaded (files, device model, counts) and how many of the build's byte runs match memory "
        "(check.differing > 0: the code in memory is not this build).";
    paths["/api/v1/emulator/{id}/listing/status"]["get"]["parameters"][0]["name"] = "id";
    paths["/api/v1/emulator/{id}/listing/status"]["get"]["parameters"][0]["in"] = "path";
    paths["/api/v1/emulator/{id}/listing/status"]["get"]["parameters"][0]["required"] = true;
    paths["/api/v1/emulator/{id}/listing/status"]["get"]["parameters"][0]["schema"]["type"] = "string";
    paths["/api/v1/emulator/{id}/listing/status"]["get"]["responses"]["200"]["description"] =
        "{loaded} and, when loaded, the fields of listing/load without labels";

    paths["/api/v1/emulator/{id}/listing/source_at"]["get"]["summary"] = "Source line covering an address";
    paths["/api/v1/emulator/{id}/listing/source_at"]["get"]["tags"].append("Debug Commands");
    paths["/api/v1/emulator/{id}/listing/source_at"]["get"]["description"] =
        "Map a Z80 address to the source line of the byte there (in the page mapped there, with an SLD) with "
        "surrounding context lines. The line adds page, column, column_end, macro_file/macro_line (where a macro's "
        "instruction is defined), check match|differs|unchecked and stale (memory is not the build's).";
    paths["/api/v1/emulator/{id}/listing/source_at"]["get"]["parameters"][0]["name"] = "id";
    paths["/api/v1/emulator/{id}/listing/source_at"]["get"]["parameters"][0]["in"] = "path";
    paths["/api/v1/emulator/{id}/listing/source_at"]["get"]["parameters"][0]["required"] = true;
    paths["/api/v1/emulator/{id}/listing/source_at"]["get"]["parameters"][0]["schema"]["type"] = "string";
    paths["/api/v1/emulator/{id}/listing/source_at"]["get"]["parameters"][1]["name"] = "address";
    paths["/api/v1/emulator/{id}/listing/source_at"]["get"]["parameters"][1]["in"] = "query";
    paths["/api/v1/emulator/{id}/listing/source_at"]["get"]["parameters"][1]["required"] = true;
    paths["/api/v1/emulator/{id}/listing/source_at"]["get"]["parameters"][1]["schema"]["type"] = "integer";
    paths["/api/v1/emulator/{id}/listing/source_at"]["get"]["parameters"][2]["name"] = "context";
    paths["/api/v1/emulator/{id}/listing/source_at"]["get"]["parameters"][2]["in"] = "query";
    paths["/api/v1/emulator/{id}/listing/source_at"]["get"]["parameters"][2]["required"] = false;
    paths["/api/v1/emulator/{id}/listing/source_at"]["get"]["parameters"][2]["schema"]["type"] = "integer";
    paths["/api/v1/emulator/{id}/listing/source_at"]["get"]["responses"]["200"]["description"] =
        "Source line(s) covering the address";

    paths["/api/v1/emulator/{id}/listing/step_line"]["post"]["summary"] = "Step to next source line";
    paths["/api/v1/emulator/{id}/listing/step_line"]["post"]["tags"].append("Debug Commands");
    paths["/api/v1/emulator/{id}/listing/step_line"]["post"]["description"] =
        "Run until the next source line of the loaded listing (skips breakpoints). "
        "Body: {max_tstates?: N} — 0/absent = ~2 s of emulated time budget.";
    paths["/api/v1/emulator/{id}/listing/step_line"]["post"]["parameters"][0]["name"] = "id";
    paths["/api/v1/emulator/{id}/listing/step_line"]["post"]["parameters"][0]["in"] = "path";
    paths["/api/v1/emulator/{id}/listing/step_line"]["post"]["parameters"][0]["required"] = true;
    paths["/api/v1/emulator/{id}/listing/step_line"]["post"]["parameters"][0]["schema"]["type"] = "string";
    paths["/api/v1/emulator/{id}/listing/step_line"]["post"]["requestBody"]["content"]["application/json"]["schema"]
        ["properties"]["max_tstates"]["type"] = "integer";
    paths["/api/v1/emulator/{id}/listing/step_line"]["post"]["responses"]["200"]["description"] =
        "Stepped (hit flag, current line/address)";

    paths["/api/v1/emulator/{id}/listing/run_to_line"]["post"]["summary"] = "Run until a source line";
    paths["/api/v1/emulator/{id}/listing/run_to_line"]["post"]["tags"].append("Debug Commands");
    paths["/api/v1/emulator/{id}/listing/run_to_line"]["post"]["description"] =
        "Run until execution reaches the given listing line (skips breakpoints). "
        "Body: {line: N, max_tstates?: M} — 0/absent = ~10 s of emulated time budget.";
    paths["/api/v1/emulator/{id}/listing/run_to_line"]["post"]["parameters"][0]["name"] = "id";
    paths["/api/v1/emulator/{id}/listing/run_to_line"]["post"]["parameters"][0]["in"] = "path";
    paths["/api/v1/emulator/{id}/listing/run_to_line"]["post"]["parameters"][0]["required"] = true;
    paths["/api/v1/emulator/{id}/listing/run_to_line"]["post"]["parameters"][0]["schema"]["type"] = "string";
    paths["/api/v1/emulator/{id}/listing/run_to_line"]["post"]["requestBody"]["content"]["application/json"]["schema"]
        ["properties"]["line"]["type"] = "integer";
    paths["/api/v1/emulator/{id}/listing/run_to_line"]["post"]["requestBody"]["content"]["application/json"]["schema"]
        ["properties"]["max_tstates"]["type"] = "integer";
    paths["/api/v1/emulator/{id}/listing/run_to_line"]["post"]["responses"]["200"]["description"] =
        "Run completed (hit flag, current line/address)";
