#pragma once
#include "emulator/media/mediaconfig.h"
#include "stdafx.h"

#include "common/inifile.h"
#include "emulator/emulatorcontext.h"
#include "emulator/io/controllers/controllerconfig.h"
#include <functional>
#include <string>

struct CONFIG;
class ModuleLogger;

class Config
{
    /// region <ModuleLogger definitions for Module/Submodule>
protected:
    const PlatformModulesEnum _MODULE = PlatformModulesEnum::MODULE_CORE;
    const uint16_t _SUBMODULE = PlatformCoreSubmodulesEnum::SUBMODULE_CORE_CONFIG;
    ModuleLogger* _logger;
    /// endregion </ModuleLogger definitions for Module/Submodule>

	// Ini file section names
private:
    static constexpr const char* misc = "MISC";
    static constexpr const char* video = "VIDEO";
    static constexpr const char* ula = "ULA";
    static constexpr const char* beta128 = "Beta128";
    static constexpr const char* leds = "LEDS";
    static constexpr const char* sound = "SOUND";
    static constexpr const char* moonsound = "MOONSOUND";
    static constexpr const char* input = "INPUT";
    static constexpr const char* colors = "COLORS";
    static constexpr const char* ay = "AY";
    static constexpr const char* saa1099 = "SAA1099";
    static constexpr const char* atm = "ATM";
    static constexpr const char* hdd = "HDD";
    static constexpr const char* rom = "ROM";
    static constexpr const char* ngs = "NGS";
    static constexpr const char* zc = "ZC";
    static constexpr const char* network = "NETWORK";
    static constexpr const char* slotsSection = "SLOTS";   // not `slots`: a Qt macro
    static constexpr const char* midi = "MIDI";
    static constexpr const char* vdac2 = "VDAC2";
    static constexpr const char* vdac4 = "VDAC4";

    // Separate ROM file variables within ROMSET profile
    static constexpr const char* romset_128 = "128";
    static constexpr const char* romset_sos = "sos";
    static constexpr const char* romset_dos = "dos";
    static constexpr const char* romset_sys = "sys";


	static constexpr TMemModel mem_model[N_MM_MODELS] =
	{
		{ "Pentagon", "PENTAGON",                MM_PENTAGON, 128,  RAM_128 | RAM_512 | RAM_1024 },
        { "ZX-Spectrum 48k", "48K",              MM_SPECTRUM48, 48, RAM_48 },
        { "ZX-Spectrum 128k", "128k",            MM_SPECTRUM128, 128, RAM_128 },
        { "ZX-Spectrum +2", "PLUS2",             MM_PLUS2, 128,  RAM_128 },
        { "ZX-Spectrum +2A", "PLUS2A",           MM_PLUS2A, 128, RAM_128 },
        { "ZX-Spectrum +3", "PLUS3",             MM_PLUS3, 128,  RAM_128 },
		{ "TS-Config", "TSL",                    MM_TSL, 4096, RAM_4096 },
		{ "ZX-Evo", "ATM3",                      MM_ATM3, 4096, RAM_4096 },
		{ "ATM-Turbo 2+ v7.10", "ATM710",        MM_ATM710, 1024, RAM_128 | RAM_256 | RAM_512 | RAM_1024 },
		{ "ATM-Turbo v4.50", "ATM450",           MM_ATM450, 512,  RAM_512 | RAM_1024 },
		{ "Profi v5", "PROFI",                   MM_PROFI, 1024, RAM_512 | RAM_1024 },
		{ "Profi v3", "PROFI3",                  MM_PROFI3, 512, RAM_512 | RAM_1024 },
		{ "Pentagon 2.666 LE", "P2666",          MM_P2666, 2048, RAM_2048 },  // short names match by prefix: "P2666LE" works too
		{ "ZS Scorpion", "SCORPION",             MM_SCORP, 256,  RAM_256 | RAM_1024 },
		{ "ZS Scorpion + PROF ROM", "PROFSCORP", MM_PROFSCORP, 256,  RAM_256 | RAM_1024 },
		{ "ZS Scorpion + GMX", "GMX",			 MM_GMX, 2048,  RAM_2048 },
		{ "Nemo's KAY", "KAY",                   MM_KAY, 256,  RAM_256 | RAM_1024 },
		{ "Quorum", "QUORUM",                    MM_QUORUM, 1024, RAM_128 | RAM_1024 },
		{ "Orel' BK-08 (LSY)", "LSY256",         MM_LSY256, 256, RAM_256 },
		{ "ZXM-Phoenix v1.0", "PHOENIX",         MM_PHOENIX, 1024, RAM_1024 | RAM_2048 },
		{ "ZX Spectrum Next", "NEXT",            MM_NEXT, 2048, RAM_1024 | RAM_2048 },  // Issue 1: 1 MB, 2: 2 MB. Issue 3 (4 MB) is asked for as 4096 through the API: this core addresses 2 MB, so it is created as 2048 with a note (Config::EffectiveRamSize); not in the menus
		{ "Sprinter 2000", "SPRINTER",           MM_SPRINTER, 4096, RAM_4096 },
	};

	/// Other names accepted for a model wherever a short name is (config HIMEM,
	/// WebAPI / MCP / CLI model names): the model table keeps one canonical
	/// short name each
	struct ModelAlias
	{
		const char* Name;
		MEM_MODEL Model;
	};
	static constexpr ModelAlias model_aliases[] =
	{
		{ "TSCONF", MM_TSL },  // TSConf technical-design D3: the scope named it TSCONF, the key stays TSL
		{ "PROFI5", MM_PROFI },  // the v5 board's own name next to PROFI3 (2026-10-01-profi-v3-v5 design section 2)
	};

protected:
	EmulatorContext* _context;
    std::string _configFilePath;

    // [MEDIA] and the legacy media keys of the loaded config (media manager)
    std::vector<MediaSetEntry> _mediaSet;
    std::vector<std::string> _mediaReport;

    // [CONTROLLERS] and the legacy [INPUT] Joystick= keyboard joysticks (controller manager)
    std::vector<controllers::ControllerSetEntry> _controllerSet;
    std::vector<std::string> _controllerReport;

    // [MIDI] Bank= (here, not in CONFIG: a field in CONFIG moves every EmulatorContext member after it, so the CPU
    // and port paths' code changes for a card no machine fits by default - ZX-bus slots tdd.md §12)
    std::string _midiBank;

public:
	static const char* GetDefaultConfig();

public:
	Config() = delete;	// Disable default constructor. C++ 11 feature
	Config(EmulatorContext* context);
	virtual ~Config();

public:
    std::string GetScreenshotsFolder();

public:
	/// Load the config for a specific platform model. The model config name is
	/// mandatory and resolves to configs/<modelConfigName>/unreal.ini (searched
	/// in the executable directory, then in the application resources).
	[[nodiscard]] bool LoadConfig(const std::string& modelConfigName);

	/// Load a config from an explicit .ini file path (custom config override)
	[[nodiscard]] bool LoadConfigFile(const std::string& filename);
	[[nodiscard]] bool ParseConfig(IniFile& inimanager);

	/// The media set the config states ([MEDIA] + legacy keys), paths resolved
	/// against the config file's folder; problems in it are in the report
	const std::vector<MediaSetEntry>& GetMediaSet() const { return _mediaSet; }
	const std::vector<std::string>& GetMediaReport() const { return _mediaReport; }

	/// The connector plugs the config states ([CONTROLLERS] + legacy [INPUT] Joystick=); problems in the report
	const std::vector<controllers::ControllerSetEntry>& GetControllerSet() const { return _controllerSet; }
	const std::vector<std::string>& GetControllerReport() const { return _controllerReport; }

	/// [MIDI] Bank= : the SoundFont 2 bank of a slot card's General MIDI synthesizer (the ZX-MultiSound's SAM2695),
	/// resolved like a ROM path. Empty = the card's default (midi/generaluser-gs.sf2, shipped from data/midi);
	/// NONE = no bank (the synthesizer stays silent, nothing is loaded)
	const std::string& GetMidiBank() const { return _midiBank; }

	/// Process-wide hook on the [MIDI] Bank= value of every config as it is read (the bank is loader state, not in
	/// CONFIG, so ConfigLoadedHook cannot reach it). The test runner keeps the shipped default bank (30 MB, about
	/// 165 ms to load per card) out of machines whose test did not ask for it. An empty hook changes nothing
	using MidiBankHook = std::function<void(std::string& bank)>;
	static void SetMidiBankHook(MidiBankHook hook);

	/// Process-wide hook called for every config that loaded and validated
	/// successfully (model resolved, model timing defaults applied) - the last
	/// step of ParseConfig, before any device is created from the config.
	/// Whatever it changes wins over the .ini: the point to overlay settings on
	/// every machine a process creates without editing the shipped configs
	/// (the test runner leaves the General Sound / MoonSound cards out unless a
	/// test asks for them). Not called for a config that failed validation.
	/// An empty hook (the default) changes nothing
	using ConfigLoadedHook = std::function<void(CONFIG&)>;
	static void SetConfigLoadedHook(ConfigLoadedHook hook);
	/// The hook installed now (empty when none): a caller that overlays its
	/// own settings for a while chains to it and puts it back afterwards
	static ConfigLoadedHook GetConfigLoadedHook();

	[[nodiscard]] bool DetermineModel(const char* model, uint32_t ramsize);

private:
	static ConfigLoadedHook& ConfigLoadedHookStorage();
	static MidiBankHook& MidiBankHookStorage();

public:

	// Model enumeration methods (static - no Config instance required)
public:
	/**
	 * @brief Get a list of all available emulator models
	 * @return Vector of model information structures
	 */
	static std::vector<TMemModel> GetAvailableModels();

	/**
	 * @brief Find a model by its short name (case-insensitive)
	 * @param shortName The short name to search for (e.g., "PENTAGON", "48K")
	 * @return Pointer to the model info, or nullptr if not found
	 */
	static const TMemModel* FindModelByShortName(const std::string& shortName);
	/// The whole name is one of the model's aliases (TSCONF, PROFI5), case-insensitive; not a prefix
	static bool IsModelAlias(const std::string& name, MEM_MODEL model);
	static const TMemModel* FindModelByEnum(MEM_MODEL model);

	/**
	 * @brief Get the full human-readable name for a memory model
	 * @param model The MEM_MODEL enum value
	 * @return Full name string (e.g., "ATM-Turbo 2+ v7.10"), or "Unknown" if not found
	 */
	static std::string GetModelFullName(MEM_MODEL model);

	/// [EVO] Fpga= value -> true for the frozen legacy BaseConf tree ("legacy"),
	/// false for the current "trdemu" tree (also for a missing or unknown value)
	static bool ParseEvoFpgaVariant(const char* value);
	/// [HDD] Scheme: NONE / ATM / NEMO / NEMO-A8 / NEMO-DIVIDE / SMUC / PROFI / DIVIDE (any case); false when unknown
	static bool ParseIdeScheme(const char* value, IDE_SCHEME& scheme);
	static const char* IdeSchemeName(IDE_SCHEME scheme);
	/// [MISC] RAMPowerOn and every automation surface's ram_power_on:
	/// RANDOM / ZERO (any case); false when unknown
	static bool ParseRamPowerOn(const std::string& value, RamPowerOn& mode);
	/// "random" / "zero": the spelling every automation surface reports
	static const char* RamPowerOnName(RamPowerOn mode);
	/// A create-time config override (EmulatorManager::Create*) that sets
	/// the power-on RAM mode over what the model's unreal.ini says
	static std::function<void(CONFIG&)> RamPowerOnOverride(RamPowerOn mode);
	/// Battery-backed settings that outlive the process: a config with no [EVO] NvramFile keeps its ZX-Evo NVRAM in
	/// @p folder as "<config folder>.nvram" (the desktop app sets it to ~/.unreal-ng/nvram). Empty (the default:
	/// tests, headless instances) = such a config keeps its NVRAM for the session only
	static void SetDefaultNvramFolder(const std::string& folder);
	/// The VDAC4 ESP's LittleFS (module cache, path.cfg) that outlives the process: a config with no [VDAC4] EspCache
	/// keeps it in @p folder (the desktop app sets ~/.unreal-ng/vdac4/zm). Empty (the default: tests, headless
	/// instances) = every board gets an empty one of its own, removed with it: each run starts from the same state
	static void SetDefaultVdac4EspCacheFolder(const std::string& folder);
	static const std::string& DefaultVdac4EspCacheFolder();

	/**
	 * @brief Map a model (+ optional RAM size) to its config folder under configs/
	 * @param model Machine model
	 * @param ramSizeKB RAM size in KB; 0 = use the model's default RAM
	 * @return Config folder name (e.g. "pentagon128k", "spectrum48")
	 */
	static std::string GetConfigFolderForModel(MEM_MODEL model, uint32_t ramSizeKB = 0);

	/**
	 * @brief Check whether a model can actually be instantiated by this build
	 *
	 * A model is creatable when BOTH hold:
	 *  - the build has a port decoder for it (PortDecoder::IsModelSupported), and
	 *  - its config folder (configs/<folder>/unreal.ini) is resolvable from the
	 *    executable / resources paths - the same resolution LoadConfig uses,
	 *    so a "creatable" answer never diverges from what Emulator::Init attempts.
	 *
	 * Surfaced via GET /emulator/status (models_creatable) and per-model
	 * "creatable" flags on GET /emulator/models so triage sessions stop
	 * discovering unsupported machines one silent 48K fallback at a time.
	 *
	 * @param model Model table entry to check (uses its defaultRAM for folder resolution)
	 * @return True when a create request for this model is expected to succeed
	 */
	static bool IsModelCreatable(const TMemModel& model);

	/**
	 * The RAM size a create / switch request really gets. The ZX Next of Issue 3 has 4 MB, which the core this emulator follows (3.02.03:
	 * an 8-bit MMU page of 8 KB) cannot address: 4096 is accepted by the API and the machine is created with 2048, with a note. It is not an
	 * offered size (no menu, not in available_ram_sizes_kb). Every other request is returned as it came.
	 *
	 * @param model Model of the request
	 * @param requestedKb Size asked for (KB)
	 * @param note Set when the size was changed: what happened and why
	 * @return The size to create with
	 */
	static uint32_t EffectiveRamSize(MEM_MODEL model, uint32_t requestedKb, std::string& note);

	// Helper methods
protected:
	void CopyStringValue(const char* src, char* dst, size_t dst_len);

	/// Strip the heritage "<file>:<quadrant>" ProfROM selector suffix if present.
	/// Quadrant selection is runtime state (ScorpionState::profromBank) and
	/// quadrant 0 is the boot quadrant, so the suffix is never part of the path.
	void StripProfRomQuadrantSuffix(char* path, size_t len);
    std::string StripComment(const char* src);
    std::string PrintModelAvailableRAM(uint32_t availRAM);

    // Model timing defaults
public:
    /// \brief Apply hardware-accurate INT position and duration defaults based on selected model.
    /// Called after DetermineModel() to ensure correct timing even if INI has wrong/missing values.
    /// User-specified non-default INI values (intstart != 13, intlen != 32) are preserved as overrides.
    void ApplyModelTimingDefaults(CONFIG& config, bool canonicalGeometry = false);
};