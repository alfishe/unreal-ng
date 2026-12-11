#include "fuzzone.h"

#include "loaders/nex/loadernex.h"
#include "loaders/rzx/rzxreader.h"
#include "loaders/rzx/rzxwriter.h"
#include "loaders/snapshot/loaderspg.h"
#include "loaders/snapshot/loaderzxp.h"
#include "loaders/tape/loader_tap.h"
#include "loaders/tape/loader_tzx.h"

#include <span>
#include <vector>

namespace corefuzz
{
const char* Name(Target target)
{
    switch (target)
    {
#define UNREAL_CORE_FUZZ_NAME(name) \
    case Target::name: return #name;
        UNREAL_CORE_FUZZ_TARGETS(UNREAL_CORE_FUZZ_NAME)
#undef UNREAL_CORE_FUZZ_NAME
    }
    return "";
}

bool FromName(const std::string& name, Target& target)
{
#define UNREAL_CORE_FUZZ_FROM(n) \
    if (name == #n)              \
    {                            \
        target = Target::n;      \
        return true;             \
    }
    UNREAL_CORE_FUZZ_TARGETS(UNREAL_CORE_FUZZ_FROM)
#undef UNREAL_CORE_FUZZ_FROM
    return false;
}

void One(Target target, const uint8_t* data, size_t size)
{
    const std::span<const uint8_t> bytes(data, size);
    switch (target)
    {
    case Target::tap:
    {
        LoaderTAP::Probe(bytes);
        LoaderTAP loader;
        loader.Load(bytes, "fuzz.tap");
        break;
    }
    case Target::tzx:
    {
        LoaderTZX::Probe(bytes);
        LoaderTZX loader;
        loader.Load(bytes, "fuzz.tzx");
        break;
    }
    case Target::rzx:
    {
        rzx::File file;
        std::string error;
        if (RzxReader::Parse(data, size, file, error))
            RzxWriter::Write(file, error);
        break;
    }
    case Target::spg:
    {
        LoaderSPG::Image image;
        std::string error;
        if (LoaderSPG::Parse(std::vector<uint8_t>(data, data + size), image, error))
            LoaderSPG::BuildSnapshotImage(image, "fuzz.spg");
        break;
    }
    case Target::zxp:
    {
        LoaderZXP loader(nullptr, "fuzz.zxp");
        loader.ParseBuffer(data, size);
        break;
    }
    case Target::nex:
    {
        LoaderNex loader(nullptr);
        NexHeader header;
        loader.Parse(std::vector<uint8_t>(data, data + size), header);
        break;
    }
    }
}
}  // namespace corefuzz
