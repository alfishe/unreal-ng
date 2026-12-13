// BMP reader ported from Inspeccy's companions/ssim-compare (commit a3fc4c9), Copyright (c) 2026, RCL (Arciel
// Rekman) and other inspeccy contributors, BSD 2-Clause: see ../LICENSE-inspeccy. PNG through lodepng.
#include "imageload.h"

#include <cstdint>
#include <fstream>
#include <iterator>
#include <vector>

#include "3rdparty/lodepng/lodepng.h"

namespace comparetools
{

namespace
{

uint32_t ReadU32(const uint8_t* p)
{
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}

uint16_t ReadU16(const uint8_t* p)
{
    return uint16_t(uint16_t(p[0]) | (uint16_t(p[1]) << 8));
}

bool LoadBmp(const std::vector<uint8_t>& bytes, const std::string& name, compare::GreyImage& out, std::string& error)
{
    if (bytes.size() < 54 || bytes[0] != 'B' || bytes[1] != 'M')
    {
        error = name + ": not a BMP";
        return false;
    }
    const uint32_t dataAt = ReadU32(&bytes[10]);
    const uint32_t headerSize = ReadU32(&bytes[14]);
    if (headerSize < 40 || 14 + size_t(headerSize) > bytes.size())
    {
        error = name + ": unsupported BMP header";
        return false;
    }
    const int32_t w = int32_t(ReadU32(&bytes[18]));
    const int32_t rawH = int32_t(ReadU32(&bytes[22]));
    const uint16_t bits = ReadU16(&bytes[28]);
    const uint32_t compression = ReadU32(&bytes[30]);
    const bool topDown = rawH < 0;
    const int32_t h = topDown ? -rawH : rawH;
    if (compression != 0 || w <= 0 || h <= 0 || w > 65535 || h > 65535)
    {
        error = name + ": only uncompressed BMPs of a sane size are supported";
        return false;
    }
    if (bits != 4 && bits != 8 && bits != 24)
    {
        error = name + ": unsupported bit depth " + std::to_string(bits);
        return false;
    }

    uint8_t palette[256] = {};
    if (bits <= 8)
    {
        uint32_t colours = ReadU32(&bytes[46]);
        if (colours == 0 || colours > (1u << bits))
            colours = 1u << bits;
        const size_t at = 14 + size_t(headerSize);
        if (at + size_t(colours) * 4 > bytes.size())
        {
            error = name + ": truncated colour table";
            return false;
        }
        for (uint32_t i = 0; i < colours; ++i)
        {
            const uint8_t* e = &bytes[at + i * 4];
            palette[i] = compare::Luma(e[2], e[1], e[0]);
        }
    }

    const size_t stride = ((size_t(w) * bits + 31) / 32) * 4;
    if (size_t(dataAt) + stride * size_t(h) > bytes.size())
    {
        error = name + ": truncated pixel data";
        return false;
    }
    out.width = w;
    out.height = h;
    out.grey.assign(size_t(w) * size_t(h), 0.0f);
    for (int32_t y = 0; y < h; ++y)
    {
        const uint8_t* row = &bytes[dataAt + stride * size_t(topDown ? y : h - 1 - y)];
        float* dest = &out.grey[size_t(y) * size_t(w)];
        for (int32_t x = 0; x < w; ++x)
        {
            if (bits == 24)
                dest[x] = float(compare::Luma(row[x * 3 + 2], row[x * 3 + 1], row[x * 3]));
            else if (bits == 8)
                dest[x] = float(palette[row[x]]);
            else
            {
                const uint8_t pair = row[x / 2];
                dest[x] = float(palette[(x & 1) ? (pair & 15) : (pair >> 4)]);
            }
        }
    }
    return true;
}

}  // namespace

bool LoadImage(const std::filesystem::path& path, compare::GreyImage& out, std::string& error)
{
    const std::string name = path.string();
    std::ifstream in(path, std::ios::binary);
    if (!in)
    {
        error = "cannot read " + name;
        return false;
    }
    std::vector<uint8_t> bytes;
    in.seekg(0, std::ios::end);
    const std::streamoff size = in.tellg();
    if (size <= 0 || size > (std::streamoff(64) << 20))
    {
        error = name + ": empty or larger than 64 MiB";
        return false;
    }
    bytes.resize(size_t(size));
    in.seekg(0);
    in.read(reinterpret_cast<char*>(bytes.data()), size);
    if (bytes.size() >= 8 && bytes[0] == 0x89 && bytes[1] == 'P' && bytes[2] == 'N' && bytes[3] == 'G')
    {
        std::vector<unsigned char> rgba;
        unsigned w = 0, h = 0;
        if (const unsigned code = lodepng::decode(rgba, w, h, bytes, LCT_RGBA, 8))
        {
            error = name + ": " + lodepng_error_text(code);
            return false;
        }
        out = compare::GreyFromRgba(rgba.data(), int(w), int(h));
        return true;
    }
    return LoadBmp(bytes, name, out, error);
}

}  // namespace comparetools
