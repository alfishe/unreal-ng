#include "loaders/rzx/rzxwriter.h"

#include <cstring>
#include <limits>

#include "common/filehelper.h"

using namespace rzx;

namespace
{
    void Put16(std::vector<uint8_t>& out, uint16_t value)
    {
        out.push_back(static_cast<uint8_t>(value));
        out.push_back(static_cast<uint8_t>(value >> 8));
    }

    void Put32(std::vector<uint8_t>& out, uint32_t value)
    {
        for (int shift = 0; shift < 32; shift += 8)
            out.push_back(static_cast<uint8_t>(value >> shift));
    }

    void Patch32(std::vector<uint8_t>& out, size_t at, uint32_t value)
    {
        for (int i = 0; i < 4; i++)
            out[at + i] = static_cast<uint8_t>(value >> (8 * i));
    }

    /// A fixed-size ASCII field, zero-padded (the name is cut to leave the terminator)
    void PutFixed(std::vector<uint8_t>& out, const std::string& text, size_t size)
    {
        for (size_t i = 0; i < size; i++)
            out.push_back(i + 1 < size && i < text.size() ? static_cast<uint8_t>(text[i]) : 0);
    }

    /// Opens a block: its id and a length placeholder; returns where the block starts
    size_t BeginBlock(std::vector<uint8_t>& out, uint8_t id)
    {
        const size_t start = out.size();
        out.push_back(id);
        Put32(out, 0);
        return start;
    }

    bool EndBlock(std::vector<uint8_t>& out, size_t start, std::string& error)
    {
        const size_t length = out.size() - start;
        if (length > std::numeric_limits<uint32_t>::max())
        {
            error = "a block over 4 GiB";
            return false;
        }
        Patch32(out, start + 1, static_cast<uint32_t>(length));
        return true;
    }
}  // namespace

std::vector<uint8_t> RzxWriter::Write(const File& file, std::string& error)
{
    std::vector<uint8_t> out;
    if (file.inputs.empty())
    {
        error = "no input recording block";
        return {};
    }

    out.insert(out.end(), {'R', 'Z', 'X', '!'});
    out.push_back(0);   // major
    out.push_back(12);  // minor
    Put32(out, 0);      // flags: not signed

    if (file.hasCreator)
    {
        const size_t start = BeginBlock(out, kBlockCreator);
        PutFixed(out, file.creator.name, 20);
        Put16(out, file.creator.major);
        Put16(out, file.creator.minor);
        if (!EndBlock(out, start, error))
            return {};
    }

    // File order; a File built by hand without one: the snapshots, then the inputs
    std::vector<BlockRef> order = file.order;
    if (order.empty())
    {
        for (size_t i = 0; i < file.snapshots.size(); i++)
            order.push_back({BlockType::Snapshot, i});
        for (size_t i = 0; i < file.inputs.size(); i++)
            order.push_back({BlockType::Input, i});
    }
    for (const BlockRef& ref : order)
    {
        const bool ok = ref.type == BlockType::Snapshot
                            ? ref.index < file.snapshots.size() && AppendSnapshot(out, file.snapshots[ref.index], error)
                            : ref.index < file.inputs.size() && AppendInput(out, file.inputs[ref.index], error);
        if (!ok)
        {
            if (error.empty())
                error = "a block reference past the File's blocks";
            return {};
        }
    }
    return out;
}

bool RzxWriter::WriteFile(const File& file, const std::string& path, std::string& error)
{
    std::vector<uint8_t> bytes = Write(file, error);
    if (bytes.empty())
        return false;
    if (!FileHelper::SaveBufferToFile(path, bytes.data(), bytes.size()))
    {
        error = "cannot write " + path;
        return false;
    }
    return true;
}

bool RzxWriter::AppendSnapshot(std::vector<uint8_t>& out, const Snapshot& snapshot, std::string& error)
{
    if (snapshot.external)
    {
        error = "external snapshots are not written (embed the image)";
        return false;
    }
    if (snapshot.data.empty() || snapshot.data.size() > kMaxSnapshotSize)
    {
        error = "snapshot image of " + std::to_string(snapshot.data.size()) + " bytes";
        return false;
    }

    const size_t start = BeginBlock(out, kBlockSnapshot);
    Put32(out, snapshot.compressed ? kSnapshotFlagCompressed : 0);
    PutFixed(out, snapshot.extension, 4);
    Put32(out, static_cast<uint32_t>(snapshot.data.size()));
    if (snapshot.compressed)
    {
        const std::vector<uint8_t> packed = Deflate(snapshot.data.data(), snapshot.data.size());
        if (packed.empty())
        {
            error = "snapshot compression failed";
            return false;
        }
        out.insert(out.end(), packed.begin(), packed.end());
    }
    else
    {
        out.insert(out.end(), snapshot.data.begin(), snapshot.data.end());
    }
    return EndBlock(out, start, error);
}

bool RzxWriter::AppendInput(std::vector<uint8_t>& out, const InputBlock& input, std::string& error)
{
    if (input.protectedFrames)
    {
        error = "protected input frames are not written";
        return false;
    }
    if (input.frames.size() > std::numeric_limits<uint32_t>::max())
    {
        error = "too many frames in an input block";
        return false;
    }

    // The frame data: fetch count, IN counter (65535: the previous frame's values), the values
    std::vector<uint8_t> frames;
    frames.reserve(input.frames.size() * 4 + input.inValues.size());
    for (size_t i = 0; i < input.frames.size(); i++)
    {
        const Frame& frame = input.frames[i];
        Put16(frames, frame.fetchCount);
        if (frame.repeated && i > 0)
        {
            Put16(frames, kRepeatFrame);
            continue;
        }
        if (frame.inCount == kRepeatFrame || static_cast<size_t>(frame.inOffset) + frame.inCount > input.inValues.size())
        {
            error = "frame " + std::to_string(i) + ": " + std::to_string(frame.inCount) + " IN values at " +
                    std::to_string(frame.inOffset) + ", the block holds " + std::to_string(input.inValues.size());
            return false;
        }
        Put16(frames, frame.inCount);
        frames.insert(frames.end(), input.inValues.begin() + frame.inOffset,
                      input.inValues.begin() + frame.inOffset + frame.inCount);
    }

    const size_t start = BeginBlock(out, kBlockInput);
    Put32(out, static_cast<uint32_t>(input.frames.size()));
    out.push_back(0);  // reserved
    Put32(out, input.tstates);
    // An empty block is stored plain: a zlib stream of nothing is no frame data
    const bool compress = input.compressed && !frames.empty();
    Put32(out, compress ? kInputFlagCompressed : 0);
    if (compress)
    {
        const std::vector<uint8_t> packed = Deflate(frames.data(), frames.size());
        if (packed.empty())
        {
            error = "input block compression failed";
            return false;
        }
        out.insert(out.end(), packed.begin(), packed.end());
    }
    else
    {
        out.insert(out.end(), frames.begin(), frames.end());
    }
    return EndBlock(out, start, error);
}
