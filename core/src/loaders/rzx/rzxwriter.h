#pragma once

/// @file rzxwriter.h
/// @brief Writes an rzx::File as an RZX 0.12 file: the codec's other half
/// (design §12, RZ-F17). No emulator dependency: the recorder
/// (emulator/rzx/rzxrecorder.h) builds the File, this turns it into bytes,
/// and RzxReader::Parse reads them back to the same File.
///
/// Layout written: the "RZX!" header (0.12, unsigned), a creator block when the
/// File has one, then the snapshot and input blocks in File::order. Snapshots
/// and input frames are zlib-compressed when their block says so; a repeated
/// frame is written with the IN counter 65535 and no values.
/// Worked example: one input block of frames {fetch 100, INs [#BF]} and
/// {fetch 90, repeated} becomes the frame data 64 00 01 00 BF  5A 00 FF FF.

#include <cstdint>
#include <string>
#include <vector>

#include "loaders/rzx/rzxformat.h"

class RzxWriter
{
public:
    /// The file's bytes; empty with `error` set when the File cannot be written
    /// (no input block, an external snapshot, a frame whose IN list does not
    /// fit its block, a failed compression)
    static std::vector<uint8_t> Write(const rzx::File& file, std::string& error);
    /// Write to a file (UTF-8 path); false with `error` set
    static bool WriteFile(const rzx::File& file, const std::string& path, std::string& error);

private:
    static bool AppendSnapshot(std::vector<uint8_t>& out, const rzx::Snapshot& snapshot, std::string& error);
    static bool AppendInput(std::vector<uint8_t>& out, const rzx::InputBlock& input, std::string& error);
};
