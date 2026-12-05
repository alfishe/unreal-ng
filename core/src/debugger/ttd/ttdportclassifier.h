#pragma once

/// @file ttdportclassifier.h
/// @brief Which port map device a port belongs to, for the TTD queries that name devices (the timeline summary, the
/// cause chain). Built once per query from the machine's port decoder; a lookup is memoised per port.

#include <bit>
#include <cstdint>
#include <string>
#include <vector>

#include "debugger/ttd/ttdtimeline.h"
#include "emulator/ports/portdecoder.h"

namespace ttd
{

/// The port map's devices (rows grouped by name) and which one a port belongs to: the matching row with the most
/// decoded address bits, so a narrow decode wins over a partial one that overlaps it. What the address alone cannot
/// tell, the access does:
/// - a Beta-128 register (trdosGated) answers by the low byte, only while TR-DOS is paged in, i.e. for code running in
///   the ROM area (CF_TRDOS pages out at the first fetch at #4000 or above); outside it the same port is the joystick,
///   a DAC, the floating bus;
/// - a Kempston joystick or mouse is only read, a Covox or SoundDrive DAC only written.
class PortClassifier
{
public:
    static constexpr int16_t kNone = -1;
    /// Where the access ran from: the ROM area (PC < #4000), above it, or not known (a TR-DOS register then matches by
    /// its low byte like any row)
    enum class From : uint8_t
    {
        Unknown = 0,
        Rom = 1,
        Ram = 2,
    };
    static From FromPc(uint16_t pc)
    {
        return pc < 0x4000 ? From::Rom : From::Ram;
    }

    PortClassifier(const PortDecoder* decoder, std::vector<TTDTimelineDevice>& devices)
    {
        if (!decoder)
            return;
        for (const PortMapEntry& e : decoder->getPortMapEntries())
        {
            const std::string name = e.device ? e.device : "";
            size_t d = 0;
            while (d < devices.size() && devices[d].name != name)
                ++d;
            if (d == devices.size())
                devices.push_back({name, 0});
            devices[d].tags |= e.tags;
            const bool readOnly = (e.tags & (Tags(PortTag::Mouse) | Tags(PortTag::Joystick))) != 0;
            const bool writeOnly = (e.tags & PortTag::SoundCovox) == Tags(PortTag::SoundCovox) ||
                                   (e.tags & PortTag::SoundSoundDrive) == Tags(PortTag::SoundSoundDrive);
            Row row{e.mask, e.match, static_cast<int16_t>(d), e.latch == PagingLatch::PFE, e.trdosGated, readOnly,
                    writeOnly};
            if (row.trdos)
            {
                row.mask &= 0x00FF;  // IsBeta128Port: the five low bytes
                row.match &= 0x00FF;
            }
            _rows.push_back(row);
        }
    }

    /// Device index of @p port, or kNone; @p out: a write (false: a read), @p from: where the instruction ran
    int16_t DeviceOf(uint16_t port, bool out = true, From from = From::Unknown)
    {
        std::vector<int16_t>& memo = _memo[(out ? 3 : 0) + static_cast<size_t>(from)];
        if (memo.empty())
            memo.assign(65536, kUnknown);
        int16_t& m = memo[port];
        if (m == kUnknown)
        {
            m = kNone;
            int best = -1;
            for (const Row& r : _rows)
            {
                if ((port & r.mask) != r.match || (out ? r.readOnly : r.writeOnly))
                    continue;
                if (r.trdos && from == From::Ram)
                    continue;  // the FDC is off the bus
                // From the ROM area a TR-DOS register is the FDC whatever else decodes the port
                const int bits = r.trdos && from == From::Rom ? 17 : std::popcount(r.mask);
                if (bits > best)
                {
                    best = bits;
                    m = r.device;
                }
            }
        }
        return m;
    }

    /// The ULA's #FE (keyboard, EAR, border, beeper): the device of the row bound to that latch
    int16_t UlaDevice() const
    {
        for (const Row& r : _rows)
            if (r.ula)
                return r.device;
        return kNone;
    }

private:
    static constexpr int16_t kUnknown = -2;
    struct Row
    {
        uint16_t mask;
        uint16_t match;
        int16_t device;
        bool ula;
        bool trdos;
        bool readOnly;
        bool writeOnly;
    };
    std::vector<Row> _rows;
    std::vector<int16_t> _memo[6];  // per direction and From, filled on first use
};

}  // namespace ttd
