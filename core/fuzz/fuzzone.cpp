#include "fuzzone.h"

#include "fdcfuzz.h"

#include "emulator/emulator.h"
#include "emulator/emulatormanager.h"
#include "loaders/nex/loadernex.h"
#include "loaders/rzx/rzxreader.h"
#include "loaders/rzx/rzxwriter.h"
#include "loaders/snapshot/loaderspg.h"
#include "loaders/snapshot/loaderzxp.h"
#include "loaders/snapshot/szx/loaderszx.h"
#include "loaders/snapshot/szx/szxreader.h"
#include "loaders/tape/loader_tap.h"
#include "loaders/tape/loader_tzx.h"

#include <cstdio>
#include <cstdlib>
#include <map>
#include <memory>
#include <span>
#include <vector>

namespace corefuzz
{
namespace
{
/// The machines of the machine targets, one per model, made on first use and kept for the process (a machine per
/// input would cost a boot each): an input loads over what the last one left, as a user's next file does
std::map<std::string, std::shared_ptr<Emulator>>& Machines()
{
    static std::map<std::string, std::shared_ptr<Emulator>> machines;
    return machines;
}

Emulator* Machine(const std::string& model)
{
    auto& machines = Machines();
    auto it = machines.find(model);
    if (it == machines.end())
    {
        // The bare Next (no boot ROM, no SD card), as the tests have it
        auto overrides = [](CONFIG& config)
        {
            config.next_boot_rom_path[0] = '\0';
            config.next_sd_path[0] = '\0';
        };
        it = machines.emplace(model, EmulatorManager::GetInstance()->CreateEmulatorWithModel(
                                         "fuzz-" + model, model, LoggerLevel::LogError, nullptr, overrides))
                 .first;
    }
    return it->second.get();
}

/// The snapshot models: a file a model cannot hold is refused by the plan on it and committed on another
constexpr const char* kSnapshotModels[] = {"48K", "128K", "PENTAGON", "PLUS3", "SCORPION"};

void ApplyOnEveryModel(const uint8_t* data, size_t size, const char* extension)
{
    const std::vector<uint8_t> bytes(data, data + size);
    for (const char* model : kSnapshotModels)
    {
        if (Emulator* machine = Machine(model))
        {
            std::string error;
            machine->ApplySnapshotData(bytes, extension, error);
        }
    }
}

/// The step limit of a controller input: libFuzzer's inputs (up to 4 KB) end before it, a longer saved one is cut
constexpr size_t kControllerSteps = 8192;

/// A controller run that left an image inconsistent: abort, as a sanitizer does, with what broke
void AbortOn(const char* target, const std::string& error)
{
    if (error.empty())
        return;
    fprintf(stderr, "%s: %s\n", target, error.c_str());
    std::abort();
}
}  // namespace

void Release()
{
    for (auto& [model, machine] : Machines())
    {
        if (machine)
            EmulatorManager::GetInstance()->RemoveEmulator(machine->GetUUID());
    }
    Machines().clear();
}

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
    case Target::szx:
    {
        szx::Stage stage;
        std::string error;
        if (SzxReader::Parse(data, size, stage, error))
            LoaderSZX::BuildImage(stage, "fuzz.szx");
        break;
    }
    case Target::sna: ApplyOnEveryModel(data, size, "sna"); break;
    case Target::z80: ApplyOnEveryModel(data, size, "z80"); break;
    case Target::szxload: ApplyOnEveryModel(data, size, "szx"); break;
    case Target::nexload:
        if (Emulator* next = Machine("NEXT"))
        {
            LoaderNex loader(next->GetContext());
            loader.Load(std::vector<uint8_t>(data, data + size));
        }
        break;
    case Target::spgload:
    {
        LoaderSPG::Image image;
        std::string error;
        if (LoaderSPG::Parse(std::vector<uint8_t>(data, data + size), image, error))
        {
            if (Emulator* tsl = Machine(LoaderSPG::kModel))
                LoaderSPG::Commit(tsl->GetContext(), image, error);
        }
        break;
    }
    case Target::wd1793:
    {
        fdcfuzz::BytesSource source(data, size);
        AbortOn("wd1793", fdcfuzz::RunWD1793(source, kControllerSteps));
        break;
    }
    case Target::upd765:
    {
        fdcfuzz::BytesSource source(data, size);
        AbortOn("upd765", fdcfuzz::RunUPD765(source, kControllerSteps));
        break;
    }
    }
}
}  // namespace corefuzz
