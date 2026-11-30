#include "ttdnextstate.h"

#include <cstring>

#include "emulator/emulatorcontext.h"
#include "emulator/io/z80n/nextstatecodec.h"
#include "emulator/memory/memory.h"
#include "emulator/memory/next/nextmemory.h"
#include "emulator/ports/models/portdecoder_next.h"

namespace ttd {

static_assert(TTDNextSystemArea::kTwinBytes == NextMemory::kSramTwinBytes, "the blob carries the whole SRAM twin");

TTDNextState::TTDNextState(PortDecoder_Next& decoder) : _decoder(decoder), _size(NextStateCodec::Save(decoder).size()) {}

void TTDNextState::TTDSaveState(uint8_t* dst) const
{
    if (!dst)
        return;
    NextStateCodec::SaveInto(_decoder, _image);
    std::memcpy(dst, _image.data(), _image.size() < _size ? _image.size() : _size);
}

void TTDNextState::TTDLoadState(const uint8_t* src)
{
    if (src)
        NextStateCodec::Load(_decoder, src, _size, _size);
}

void TTDNextState::TTDAfterRestore(const TTDRestoreContext& context)
{
    (void)context;
    NextStateCodec::AfterRestore(_decoder);
}

uint64_t TTDNextState::TTDHashState() const
{
    uint64_t h = 0xcbf29ce484222325ULL;  // FNV-1a offset basis
    for (uint8_t byte : NextStateCodec::Save(_decoder))
    {
        h ^= byte;
        h *= 0x100000001b3ULL;  // FNV-1a prime
    }
    return h;
}

void TTDNextSystemArea::TTDSaveState(uint8_t* dst) const
{
    if (!dst)
        return;
    Memory* memory = &_memory;
    for (unsigned i = 0; i < kPages; i++)
        std::memcpy(dst + i * 16384, memory->ROMPageHostAddress(static_cast<uint8_t>(kFirstPage + i)), 16384);
    std::memcpy(dst + kAreaBytes, memory->CacheBase(), kTwinBytes);
}

void TTDNextSystemArea::TTDLoadState(const uint8_t* src)
{
    if (!src)
        return;
    Memory* memory = &_memory;
    for (unsigned i = 0; i < kPages; i++)
        std::memcpy(memory->ROMPageHostAddress(static_cast<uint8_t>(kFirstPage + i)), src + i * 16384, 16384);
    std::memcpy(memory->CacheBase(), src + kAreaBytes, kTwinBytes);
}

uint64_t TTDNextSystemArea::TTDHashState() const
{
    // FNV-1a over 64-bit words (a byte at a time over 256 KB would be a fifth of a millisecond per frame)
    uint64_t h = 0xcbf29ce484222325ULL;
    constexpr size_t kPageBytes = 16384;
    for (unsigned i = 0; i < kPages; i++)
    {
        const uint8_t* page = _memory.ROMPageHostAddress(static_cast<uint8_t>(kFirstPage + i));
        for (size_t offset = 0; offset < kPageBytes; offset += sizeof(uint64_t))
        {
            uint64_t word;
            std::memcpy(&word, page + offset, sizeof(word));
            h ^= word;
            h *= 0x100000001b3ULL;  // FNV-1a prime
        }
    }
    const uint8_t* twin = _memory.CacheBase();
    for (size_t offset = 0; offset < kTwinBytes; offset += sizeof(uint64_t))
    {
        uint64_t word;
        std::memcpy(&word, twin + offset, sizeof(word));
        h ^= word;
        h *= 0x100000001b3ULL;
    }
    return h;
}

}  // namespace ttd
