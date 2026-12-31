    // ZX-MultiSound state and MIDI control (ZX-MultiSound tdd-integration.md §5) - DeviceState::MultiSound / Midi and
    // MidiControl, the same trees and actions as CLI `multisound` / `midi`, Lua / Python multisound_state(),
    // midi_state(), midi_panic() and the MCP aspects audio_multisound / audio_midi. Peeked: reading changes nothing.
    {
        auto idParameter = [](Json::Value& operation) {
            operation["parameters"][0]["name"] = "id";
            operation["parameters"][0]["in"] = "path";
            operation["parameters"][0]["required"] = true;
            operation["parameters"][0]["schema"]["type"] = "string";
        };

        Json::Value& state = paths["/api/v1/emulator/{id}/state/audio/multisound"]["get"];
        state["summary"] = "Get the ZX-MultiSound card";
        state["tags"].append("Audio State");
        state["description"] =
            "card, slot, options (text, dip {ym, saa, gs, sd}, gs_ram, ctrl_mask with ctrl_mask_note for the unofficial "
            "classic mask), fit, adapter, source, shadowed_devices (the built-ins the slot shadows or took out: id, name, "
            "state), logic (the CPLD: ym_chip, ym_read_status, fm_muted, saa_clock, rom_lock, the GS mailbox latches and "
            "flags, dac[4]: the DAC registers as latched), ym (master_clock_hz, selected_chip, ratio_phase, chips[2] "
            "{index, part, address_latch, status, ssg: "
            "the AY report of /state/audio/ay/{chip}, fm: the YM2203 report of /state/audio/fm/{chip}}), saa "
            "(registers_hex, address_latch, sound_enabled, sync, clock_enabled, chip_clock_hz, voices[6], noise[2], "
            "envelopes[2], output levels), gs (the /state/audio/gs report plus firmware_ready, cpu_steps, dac_fetches), "
            "dac[4] (the output stage: channel, side, sample, volume), midi (line, bank, bytes_received, framing_errors, active_voices), time";
        idParameter(state);
        state["responses"]["200"]["description"] = "The card's report";
        state["responses"]["404"]["description"] = "Emulator not found, or no ZX-MultiSound fitted (POST slots/zxbus.next/plug {card: multisound})";

        // The Sprinter's ISA Ultra GS (docs/inprogress/2026-12-27-ultrags): DeviceState::UltraGs, the same tree as CLI
        // `ultrags`, Lua / Python ultrags_state() and the MCP aspect audio_ultrags
        Json::Value& ug = paths["/api/v1/emulator/{id}/state/audio/ultrags"]["get"];
        ug["summary"] = "Get the Sprinter ISA Ultra GS card";
        ug["tags"].append("Audio State");
        ug["description"] =
            "available, cards[] {slot, ultra_gs (base, gs_alias, bulk_alias, mode, board picogus | picomem, status, last_error, gs_status, "
            "gs_error, memory {pool_bytes, free_bytes, largest_free_bytes, objects, transfer_active}, music {state, "
            "format mod | s3m | mp3 | flac | pcm, channels, order, song_length, row, speed, bpm}, media {available, drives[] "
            "{slot (the media slot: usb.ultrags, sd.ultrags), unit, connection, state, filesystem, sectors, changes}, "
            "state, reason, track {format, source, title, artist, album, rate_hz, channels, bits, bitrate, position_ms, "
            "duration_ms, bad_frames}, buffered_bytes, buffer_bytes, underruns, module_load {active, loaded_bytes, "
            "total_bytes}, work {decoded_frames, decode_us, read_bytes, read_us, ...}}, voices_in_use, effects, music_volume, "
            "effects_volume, main_volume, frames_rendered)}";
        idParameter(ug);
        ug["responses"]["200"]["description"] = "The card's report";
        ug["responses"]["404"]["description"] = "Emulator not found, or no Ultra GS fitted ([ISA] Slot1=ULTRAGS)";

        // The Sprinter's ISA Wild Sound (docs/inprogress/2026-10-09-wildsound): DeviceState::WildSound, the same tree as
        // CLI `wildsound`, Lua / Python wildsound_state() and the MCP aspect audio_wildsound
        Json::Value& ws = paths["/api/v1/emulator/{id}/state/audio/wildsound"]["get"];
        ws["summary"] = "Get the Sprinter ISA Wild Sound card";
        ws["tags"].append("Audio State");
        ws["description"] =
            "available, cards[] {slot, wild_sound (the slot report: mode ay | xm, unlocked, chip, register, next_read, "
            "stream {command, command_name, size, pos, fifo, packets, error}, storage {used, size, descriptors, "
            "track_bytes, instruments, samples_complete, sample_bytes}, track {name, channels, speed, bpm, frequencies, "
            "song_length, restart, patterns}, ay[2] {registers, duty}), player {playing, order, pattern, row, tick, speed, "
            "bpm, global_volume, rows_played, output_rate, channels[] {active, instrument, note, volume, panning, period, "
            "hz}}, ay_chips[2] (the AY report of /state/audio/ay/{chip})}";
        idParameter(ws);
        ws["responses"]["200"]["description"] = "The card's report";
        ws["responses"]["404"]["description"] = "Emulator not found, or no Wild Sound fitted ([ISA] Slot1=WILDSOUND)";

        Json::Value& midi = paths["/api/v1/emulator/{id}/state/audio/midi"]["get"];
        midi["summary"] = "Get the MIDI line and synthesizer (SAM2695)";
        midi["tags"].append("Audio State");
        midi["description"] =
            "slot, synthesizer, line (source, port, bit, connected, level, edges, last_change_time), bank (status, name, "
            "source, error), parts[16] (channel 1-16, program 1-128, bank_msb, rhythm, preset name, volume, pan, "
            "expression, pitch_bend, active_voices, keys and notes sounding, muted), polyphony_limit, active_voices, "
            "fading_voices, master_volume, effects, counters (bytes_received, framing_errors, dropped_busy, "
            "dropped_queue_full, sysex_received, sysex_overflows, voices_stolen, notes_dropped, stream_overruns)";
        idParameter(midi);
        midi["responses"]["200"]["description"] = "The MIDI report";
        midi["responses"]["404"]["description"] = "Emulator not found, or no MIDI synthesizer fitted";

        Json::Value& control = paths["/api/v1/emulator/{id}/control/audio/midi"]["post"];
        control["summary"] = "MIDI control: panic";
        control["tags"].append("Audio State");
        control["description"] =
            "panic: every voice of the synthesizer stops (All Sound Off on all 16 parts); the controllers, programs and "
            "the MIDI stream in progress stay. Applied at the next instruction boundary as a TTD live input (journaled "
            "while recording, replayed). The bank is configuration ([MIDI] Bank=): changed through the slots, a restart";
        idParameter(control);
        control["requestBody"]["content"]["application/json"]["schema"]["type"] = "object";
        control["requestBody"]["content"]["application/json"]["schema"]["properties"]["action"]["type"] = "string";
        control["requestBody"]["content"]["application/json"]["schema"]["properties"]["action"]["enum"].append("panic");
        control["responses"]["200"]["description"] = "{ok, action, message}";
        control["responses"]["400"]["description"] = "Unknown action";
        control["responses"]["404"]["description"] = "No MIDI synthesizer fitted";
        control["responses"]["409"]["description"] = "A TTD replay owns the input";
    }
