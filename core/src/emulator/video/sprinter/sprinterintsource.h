#pragma once

#include <cstdint>
#include <vector>

#include "emulator/cpu/z80.h"
#include "emulator/video/sprinter/sprintervideorenderer.h"

class SprinterVideoRam;
class CovoxBlaster;
struct SprinterPldState;

/// The Sprinter's /INT (Sprinter tdd-video §5): not a fixed position but the
/// mode table in video RAM decides it.
///
/// Rule (MAME update_int, sprinter.cpp:1278-1313; MAN §4.6): walk the squares
/// row by row in beam order; a square whose Mode0 byte matches %1111 11x1
/// (blank + INT) arms, and the first following square in the same row without
/// the pattern fires an INT on the last (8th) line of that square row. MAME puts
/// it at that square's beam column scr_a = a + 6 (2 square rows above b = 0 for
/// the top border).
///
/// The edge itself is the PLD's (VIDEO2.TDF, SP2_ACEX.TDF:744): INTT is clocked
/// by CT5, which rises 2 T into each 4-T square period, and INT_X is set on its
/// rising edge - the first square without the pattern, 2 T after the video logic
/// starts reading that square. The renderer reads square a at T 12 + 4a of the
/// line (HOLD #77), so the INT is at T 14 + 4a: kIntBeforeMameT = 10 T before
/// MAME's 4 x scr_a = 24 + 4a. MAME's place makes the INT-to-picture distance of
/// the Spectrum mode 17 980 T where the PLD gives 17 990 (Pentagon: 17 988), so
/// multicolor timed for a Pentagon raced 10 T late (Sprinter TODO, research-zx-mode
/// §7.1). The pulse lasts 32 T at 3.5 MHz.
///
/// Worked example: in a 320-line frame, row b = 30 has squares a = 40..45 with
/// Mode0 = #FD and a = 46 without. Beam row scr_b = 32, column scr_a = 52: MAME's
/// INT is on line 32 x 8 + 7 = 263 at pixel 52 x 16 = 832, base T-state
/// 263 x 224 + 832 / 4 = 59 120; the PLD's edge is 10 T earlier, at 59 110.
///
/// The Game configuration has its own rule (sprintergamevideo.h): an INT after each of the 8 lines of such a square, one
/// CT5 period later, at the place the grid offsets give it. Its picture gives the list (SetBeamVideo).
///
/// One INT per pulse: the acknowledge ends it (unverified - MAME keeps the line
/// for the full 32 T; see the Sprinter TODO). Positions are base T-states (3.5
/// MHz); the CPU's frame T-state is divided by the clock multiplier.
class SprinterIntSource : public IInterruptSource
{
public:
    static constexpr uint32_t kPulseTStates = 32;
    static constexpr uint32_t kLineTStates = 224;
    static constexpr uint8_t kSquareColumns = 56;
    /// The renderer reads square a at T kSquareReadT + 4a of the line (HOLD #77)
    static constexpr uint32_t kSquareReadT = 12;
    /// CT5 rises this many T into each 4-T square period (VIDEO2.TDF:297-298: CT[5..3] steps on CT[2..0] 6 -> 0)
    static constexpr uint32_t kCt5RiseInSquareT = 2;
    /// The PLD's INT edge before MAME's beam position of the square (see above): 24 + 4a - (14 + 4a)
    static constexpr uint32_t kIntBeforeMameT = 24 - (kSquareReadT + kCt5RiseInSquareT);
    /// Base T-state of the frame, mod 4, at which CT5 rises: every INT edge sits here (INTT is clocked by CT5), and so
    /// does the PLD's 4-T CT5 square wave that the original waits follow (SprinterOrigWaits). Lines (224 T) and both
    /// frames (71 680 / 69 888 T) are multiples of 4, so one value holds for every line and frame
    static constexpr uint32_t kCt5RiseT = (kSquareReadT + kCt5RiseInSquareT) % 4;
    static_assert(kIntBeforeMameT == 10, "MAME's place is 10 T after the PLD's edge (research-zx-mode §7.1)");
    static_assert(kLineTStates % 4 == 0, "the CT5 period divides a line");

    SprinterIntSource(EmulatorContext* context, const SprinterVideoRam& vram);

    /// region <IInterruptSource>
    bool IsIntAsserted(uint32_t t) override;
    uint8_t AcknowledgeInterrupt(uint32_t t) override;
    /// The next pulse start of the frame or the Covox-Blaster's next request, whichever comes first
    uint32_t NextAssertT(uint32_t t) override;
    /// endregion </IInterruptSource>

    /// The keyboard interrupt (ALL_MODE bits 0 and 3, MAME on_kbd_data): a byte
    /// from the keyboard arrived. The PLD's one INT flip-flop holds it until the
    /// acknowledge (PLD SP2_1K30.TDF INT_X), which answers #FF like the frame INT
    void LatchKeyboardInt()
    {
        changeCount++;
        _keyboardInt = true;
    }
    bool KeyboardIntLatched() const { return _keyboardInt; }

    /// The Covox-Blaster's half-ring request (PLD CBL_INT, ORed into INT_X): its own flip-flop,
    /// cleared by the same acknowledge (vector #FF)
    void SetCovoxBlaster(CovoxBlaster* cbl);

    /// The mode table changed (a blank + INT byte, RGMOD bit 0, the frame length):
    /// the INT list is rebuilt at the next query
    void Invalidate()
    {
        changeCount++;
        _dirty = true;
    }
    /// A mode byte at video RAM address `addr` changed (SprinterVideoRam::SetIntModeListener)
    void NoteModeByte(uint32_t addr)
    {
        changeCount++;
        if (_beam)
            _dirtyRows |= uint64_t{1} << ((addr >> 2) & 63);
        else
            _dirty = true;
    }
    /// The configuration's beam-ordered picture gives the INT list (Game), null = Standard's rule. `pld` holds HOLD
    void SetBeamVideo(SprinterBeamVideo* beam, const SprinterPldState* pld);
    /// RGMOD bit 0 and the frame height (320 or 312 lines)
    void SetModePage(uint8_t page);
    void SetFrameLines(uint16_t lines);
    void Reset();

    /// INT start positions in base T-states of the frame, ascending
    const std::vector<uint32_t>& Positions();

    /// The same list for a frame height, built anew by the active configuration's rule (reports; nothing changes)
    std::vector<uint32_t> ListFor(uint8_t modePage, uint16_t frameLines) const;

    /// region <State (TTD): the inputs of the INT list and the PLD's INT flip-flop; the list itself is rebuilt>
    uint8_t ModePage() const { return _modePage; }
    uint16_t FrameLines() const { return _frameLines; }
    /// The pulse the last acknowledge ended (frame x length + start), -1 = none
    int64_t AckedPulse() const { return _ackedPulse; }
    void RestoreState(uint8_t modePage, uint16_t frameLines, int64_t ackedPulse, bool keyboardInt)
    {
        changeCount++;
        _modePage = modePage & 1;
        _frameLines = frameLines;
        _ackedPulse = ackedPulse;
        _keyboardInt = keyboardInt;
        _dirty = true;
    }
    /// endregion

    /// Standard's list (MAME's walk, the PLD's edge) for a given mode page and height
    static std::vector<uint32_t> ComputePositions(const SprinterVideoRam& vram, uint8_t modePage, uint16_t frameLines);

private:
    uint32_t Multiplier() const;
    /// What the Game picture needs to place its INTs
    SprinterVideoInputs BeamInputs(uint8_t modePage, uint16_t frameLines) const;
    /// The pulse covering base T-state `raster` of frame `frame` (id = frame x length + start), or -1
    int64_t PulseAt(uint64_t frame, uint32_t raster);

    EmulatorContext* _context;
    const SprinterVideoRam& _vram;
    std::vector<uint32_t> _positions;
    bool _dirty = true;
    SprinterBeamVideo* _beam = nullptr;       ///< the Game configuration's picture
    const SprinterPldState* _pld = nullptr;   ///< HOLD, for _beam
    uint64_t _dirtyRows = 0;                  ///< mode table rows written since the list was built (_beam)
    uint8_t _modePage = 0;
    uint16_t _frameLines = 320;
    int64_t _ackedPulse = -1;
    bool _keyboardInt = false;
    CovoxBlaster* _cbl = nullptr;
};
