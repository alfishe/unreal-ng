#include "ttdprofipaging.h"

#include "emulator/emulatorcontext.h"
#include "emulator/platform.h"

#include <cstring>

namespace ttd {

TTDProfiPaging::TTDProfiPaging(EmulatorContext* context) : _context(context) {}

ProfiPagingState TTDProfiPaging::Snapshot() const
{
    ProfiPagingState blob{};
    if (!_context)
        return blob;

    const EmulatorState& state = _context->emulatorState;

    blob.pDFFD = state.pDFFD;
    blob.switches = static_cast<uint8_t>((state.profi.turboSwitch ? 0x01 : 0) | (state.profi.cpmSwitch ? 0x02 : 0) |
                                         (state.profi.covoxReachable ? 0x04 : 0));
    std::memcpy(blob.profiPalette, state.profi.palette, sizeof(blob.profiPalette));

    return blob;
}

void TTDProfiPaging::TTDSaveState(uint8_t* dst) const
{
    if (!_context || !dst)
        return;

    const ProfiPagingState blob = Snapshot();
    std::memcpy(dst, &blob, sizeof(blob));
}

void TTDProfiPaging::TTDLoadState(const uint8_t* src)
{
    if (!_context || !src)
        return;

    ProfiPagingState blob{};
    std::memcpy(&blob, src, sizeof(blob));

    EmulatorState& state = _context->emulatorState;
    state.pDFFD = blob.pDFFD;
    state.profi.turboSwitch = blob.switches & 0x01;
    state.profi.cpmSwitch = (blob.switches >> 1) & 0x01;
    state.profi.covoxReachable = (blob.switches >> 2) & 0x01;
    std::memcpy(state.profi.palette, blob.profiPalette, sizeof(blob.profiPalette));

    // The caller re-runs the paging decode (Memory::UpdateZ80Banks) after every
    // serializer has loaded, so the restored map takes effect there - see
    // TimeTravelController::RestoreCheckpoint. The video mode is re-derived from
    // pDFFD by Screen::InitRaster on the next frame.
}

uint64_t TTDProfiPaging::TTDHashState() const
{
    if (!_context)
        return 0;

    const ProfiPagingState blob = Snapshot();

    uint64_t h = 0xcbf29ce484222325ULL;  // FNV-1a offset basis
    const uint8_t* bytes = reinterpret_cast<const uint8_t*>(&blob);
    for (size_t i = 0; i < sizeof(blob); ++i)
    {
        h ^= static_cast<uint64_t>(bytes[i]);
        h *= 0x100000001b3ULL;           // FNV-1a prime
    }

    // Fold in the DOS-latch/session flags (2026-09-25 reconciliation report, gap T4):
    // MachineStateSnapshot never hashes `flags` itself, so without this a checkpoint
    // differing only in CF_TRDOS/CF_DOSPORTS (e.g. mid-#3Dxx-trap or mid-magic-button)
    // was invisible to the divergence detector, even though TTDLoadState/TTDChipsetState
    // restore those bits correctly. Deliberately not added to Snapshot()/the persisted
    // blob - this only widens what the hash covers, not what gets saved/restored.
    const uint8_t dosFlags = _context->emulatorState.flags & (CF_TRDOS | CF_DOSPORTS);
    h ^= static_cast<uint64_t>(dosFlags);
    h *= 0x100000001b3ULL;

    return h;
}

}  // namespace ttd
