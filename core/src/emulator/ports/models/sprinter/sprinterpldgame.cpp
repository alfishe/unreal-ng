#include "sprinterpldgame.h"

#include <cstring>

#include "emulator/ports/models/portdecoder_sprinter.h"
#include "emulator/ports/models/sprinter/sprinterpldstandard.h"
#include "emulator/ports/models/sprinter/sprinterpldstate.h"

SprinterPldGame::SprinterPldGame()
{
    _descriptor.name = "Game";
    _descriptor.fullHash = kFullHash;
    _descriptor.headHash = kHeadHash;
    _descriptor.streams = {{kFullHash, "GAME_00.ACX from #0100 = LDConf's GC.BIN = titd-k30.acx (\"Thunder in the Deep\")"}};
}

bool SprinterPldGame::InitialCells(uint8_t* cells) const
{
    // Standard's embedded RAM contents, except RET_PORT (MAME sprinter.cpp:1162; the BIOS return, see the header)
    std::memcpy(cells, SprinterPldStandard::kCells, sizeof(SprinterPldStandard::kCells));
    cells[kRetPortCell - 0xC0] = kRetPortValue;
    return true;
}

bool SprinterPldGame::ReadCode([[maybe_unused]] PortDecoder_Sprinter& decoder, uint8_t code, [[maybe_unused]] uint16_t port,
                               uint8_t& value)
{
    // No AY and no mouse block: nothing drives the bus. The mouse itself stays reachable, on the Z84C15's SIO B
    if (code != SprinterCode::AyRead && code != SprinterCode::KempstonMouse)
        return false;
    value = 0xFF;
    return true;
}

bool SprinterPldGame::WriteCode(PortDecoder_Sprinter& decoder, uint8_t code, uint16_t port, uint8_t value)
{
    switch (code)
    {
        case SprinterCode::AyAddress:
        case SprinterCode::AyData:
            return true;  // no AY
        case SprinterCode::Border:
            // The border register has bits 0-3 only (color, tape out): bit 4, the beeper, is not there
            decoder.StandardWriteCode(code, port, value & 0xEF);
            return true;
        default:
            return false;
    }
}

void SprinterPldGame::OnActivate(SprinterPldState& pld)
{
    (void)pld;
    // The decoder starts the picture at the frame and T the load ended (SprinterBeamVideo::Start)
    _video.Start(0, 0);
}

void SprinterPldGame::SaveState(uint8_t* dst) const
{
    // The frame-start state: the registers as the frame began, beam position 0. How far the picture has been run
    // inside the frame is not machine state - it depends on when the screen last caught up (a seek's repaint, a
    // rendered or a skipped frame); running from the frame start gives the same registers again. A checkpoint sits at
    // the frame start anyway, right after the frame start closed the frame before
    SprinterGameVideoState state = _video.State();
    state.beam = state.frameStart;
    state.beamT = 0;
    std::memcpy(dst, &state, sizeof(state));
}

void SprinterPldGame::LoadState(const uint8_t* src)
{
    SprinterGameVideoState state;
    std::memcpy(&state, src, sizeof(state));
    _video.SetState(state);
}

bool SprinterPldGame::LoadOlderState(const uint8_t* src, size_t size)
{
    // offset, frame offset, 2 unused, beam T (u32), frame (u64)
    if (size != 16)
        return false;
    SprinterGameVideoState state;
    state.frameStart.offset = src[1];
    state.beam = state.frameStart;
    std::memcpy(&state.frame, src + 8, sizeof(state.frame));
    _video.SetState(state);
    return true;
}
