#pragma once
#include "stdafx.h"

#include <bit>

#include "sysdefs.h"
#include "common/sound/aystereomode.h"
#include "common/sound/filters/filtervoicing.h"
#include "emulator/io/sprinter/isa/isaslotconfig.h"
#include "emulator/slots/slotconfig.h"
#include "emulator/platforms/atm/atmstate.h"
#include "emulator/platforms/gmx/gmxstate.h"
#include "emulator/platforms/p2666/p2666state.h"
#include "emulator/platforms/profi/profistate.h"
#include "emulator/platforms/scorpion/scorpionstate.h"
#include "emulator/platforms/zxevo/evostate.h"

#include <type_traits>

#define EMUL_DEBUG
#define TRASH_PAGE

// region <Notification center events>
constexpr char const* NC_LOGGER_SETTINGS_MODULES_CHANGE = "LOGGER_SETTINGS_MODULES";
constexpr char const* NC_LOGGER_SETTINGS_SUBMODULES_CHANGE = "LOGGER_SETTINGS_SUBMODULES";


// region <GLOBAL MessageCenter Notifications>

// These events are broadcast globally and do not carry emulator instance identification.
// Subscribe ONCE in application/component constructor, not per-emulator-instance.
// Examples: MainWindow constructor, automation listeners.
constexpr char const* NC_EMULATOR_INSTANCE_CREATED = "EMULATOR_INSTANCE_CREATED"; // New emulator instance created (payload: emulator ID)
constexpr char const* NC_EMULATOR_INSTANCE_DESTROYED = "EMULATOR_INSTANCE_DESTROYED"; // Emulator instance destroyed (payload: emulator ID)
constexpr char const* NC_EMULATOR_SELECTION_CHANGED = "EMULATOR_SELECTION_CHANGED";  // Emulator selection changed (payload: EmulatorSelectionPayload)

// endregion </GLOBAL MessageCenter Notifications>

// region <PER-EMULATOR-INSTANCE MessageCenter Notifications>

// These events are broadcast BY specific emulator instances during their lifecycle.
// When multiple emulators exist, all listeners receive events from ALL instances.
// Listeners must filter events by emulator ID (if payload supports it) or by comparing
// against their adopted emulator reference to avoid processing events from wrong instances.
// Subscribe when adopting an emulator, unsubscribe when releasing it.
constexpr char const* NC_EMULATOR_STATE_CHANGE = "LOGGER_EMULATOR_STATE";       // Emulator state change (Initialized/Run/Pause/Resume/Stop) — payload: EmulatorStateChangePayload (instance-tagged since Sprint 0 / GDB TDD §6.3)
constexpr char const* NC_SYSTEM_RESET = "RESET";                                // System reset event
constexpr char const* NC_EXECUTION_CPU_STEP = "CPU_STEP";                       // CPU step(s) executed; the end of a direct run carries CpuStepPayload (did a breakpoint stop it)
constexpr char const* NC_RUN_CONTROL_CHANGED = "RUN_CONTROL_CHANGED";             // An automation session took / released control, an explicit take took over an implicit one, the user took it back, its lease expired, a re-take was refused - payload: RunControlChangedPayload
constexpr char const* NC_RUN_PACE = "RUN_PACE";                                   // An instance's paced run changed: preset, interval, started, stopped (execution::RunPacer) - payload: RunPacePayload
constexpr char const* NC_SURFACE_CONTEXT = "SURFACE_CONTEXT";                  // An instance's control-surface context changed (ctx.set: play, ttd, ttd.timecode, debug.*) - payload: SurfaceContextPayload
constexpr char const* NC_ACTION_CATALOGUE = "ACTION_CATALOGUE";                   // An action was registered or dropped (the Qt client's GUI actions) - payload: ActionCatalogueChangedPayload (the registry's revision, the protocol's catalogue_rev; process-wide)
constexpr char const* NC_SURFACE_TARGET = "SURFACE_TARGET";                       // The followed instance, the views (focus order, active instances) or a surface session's target changed (actions::TargetState) - payload: SurfaceTargetPayload (process-wide)
constexpr char const* NC_COMPANION_CHANGED = "COMPANION_CHANGED";                 // A companion client asked to pair, was paired, denied or revoked; a pairing expired or was cancelled - payload: CompanionChangedPayload (process-wide, no emulator id)
constexpr char const* NC_BREAKPOINTS_CHANGED = "BREAKPOINTS_CHANGED";             // The breakpoint set changed — payload: BreakpointsChangedPayload (posted by BreakpointManager::RebuildFilters)
constexpr char const* NC_SCRIPT_CALLBACKS_CHANGED = "SCRIPT_CALLBACKS_CHANGED";   // A script callback was added, removed, suspended, disabled, resumed or got a new policy - payload: ScriptCallbacksChangedPayload
constexpr char const* NC_FRAME_WATCH = "FRAME_WATCH";   // An armed frame watch was added, removed, hit or failed - payload: FrameWatchPayload (debugger/watch/framewatch.h)
constexpr char const* NC_DEBUG_EDITED = "DEBUG_EDITED";       // A tool edited the machine (registers, memory, a port, other state: Emulator::EditMemoryFromTool) - payload: DebugEditedPayload
constexpr char const* NC_DEBUG_TARGETS_CHANGED = "DEBUG_TARGETS_CHANGED";   // The CPUs a debugger can stop on changed (a sound card with a CPU fitted, switched or removed) - payload: DebugTargetsChangedPayload
constexpr char const* NC_SECTION_TIMER = "SECTION_TIMER";   // The section timer started, stopped, was cleared or stopped the machine at a slow pass - payload: SectionTimerPayload (debugger/analyzers/sectiontimer)
constexpr char const* NC_EXECUTION_BREAKPOINT = "BREAKPOINT";                   // Breakpoint triggered — payload: BreakpointTriggeredPayload (instance-tagged since Sprint 0 / GDB TDD §6.3)
constexpr char const* NC_SCANLINE_BOUNDARY = "SCANLINE_BOUNDARY";               // Scanline boundary reached (debug stepping only)

constexpr char const* NC_AUDIO_FRAME_REFRESH = "AUDIO_FRAME_REFRESH";           // Audio frame ready (TODO: add emulator ID to payload)
constexpr char const* NC_VIDEO_FRAME_REFRESH = "VIDEO_FRAME_REFRESH";           // Video frame ready (payload: EmulatorFramePayload with ID)
constexpr char const* NC_VIDEO_MODE_CHANGED = "VIDEO_MODE_CHANGED";             // Video mode switched: framebuffer geometry (and possibly its address) changed - consumers holding raw pointers or cached dimensions must re-attach (payload: EmulatorFramePayload with ID)
constexpr char const* NC_VIDEO_VIEWPORT_CHANGED = "VIDEO_VIEWPORT_CHANGED";     // The display viewport (the crop of an overscan frame) changed: a front end crops its picture the same (payload: EmulatorFramePayload with ID)

constexpr char const* NC_FDD_MOTOR_STARTED = "FDD_MOTOR_START";                 // Floppy drive motor started
constexpr char const* NC_FDD_MOTOR_STOPPED = "FDD_MOTOR_STOP";                  // Floppy drive motor stopped
constexpr char const* NC_FDD_DISK_INSERTED = "FDD_DISK_INSERT";                 // Disk image inserted (payload: FDDDiskPayload)
constexpr char const* NC_FDD_DISK_EJECTED = "FDD_DISK_EJECT";                   // Disk image ejected (payload: FDDDiskPayload)
constexpr char const* NC_FDD_DISK_PENDING_WRITE = "FDD_DISK_PENDING_WRITE";     // Disk has unsaved changes (payload: FDDDiskPayload)
constexpr char const* NC_FDD_DISK_WRITTEN = "FDD_DISK_WRITTEN";                 // Disk saved, dirty flag cleared (payload: FDDDiskPayload)
constexpr char const* NC_FDD_DISK_SAVE_RETARGETED = "FDD_DISK_SAVE_RETARGETED"; // Original format refused the image, saved losslessly as UDI instead (payload: FDDDiskPayload, _reason set)
constexpr char const* NC_FDD_STATE_CHANGED = "FDD_STATE_CHANGED";               // FDC/FDD state changed: selected drive, side, track, sector, motor (payload: FDDStatePayload). Posted only on change - UIs cache it, no polling

constexpr char const* NC_FDC_STATE_CHANGED = "FDC_STATE_CHANGE"; // WD1793 visible state changed: drive/side/track/sector/command/motor (payload: FDCStatePayload). Diff-gated — posted only when the observed tuple actually changes
constexpr char const* NC_FEATURE_CHANGED = "FEATURE_CHANGED";                   // Feature toggled or mode changed (payload: FeatureChangedPayload). Posted AFTER all UpdateFeatureCache() calls complete so caches are consistent when observers fire. Informational — caches are already up to date.
constexpr char const* NC_SPEED_CHANGED = "SPEED_CHANGED";                       // Speed multiplier or turbo mode changed (payload: SpeedChangedPayload). Posted from Core after state is committed.
constexpr char const* NC_DISK_AUTOSTART = "DISK_AUTOSTART";                       // TR-DOS disk autostart outcome or refusal (payload: DiskAutostartPayload). Posted from Emulator::AutostartDisk.
constexpr char const* NC_FILE_LOADED = "FILE_LOADED";                           // Snapshot / tape / disk file loaded or load failed (payload: FileLoadedPayload). Posted from Emulator after the loader returns.
constexpr char const* NC_GUEST_PROGRAM = "GUEST_PROGRAM";                       // The guest read a program file (NEX, SNX, SNA, TAP, SPG, ...) from a block medium (payload: GuestProgramPayload). Posted from the emulation thread by GuestProgramWatch; the host never loaded it, so this is the only way a game profile finds a title started inside the machine
constexpr char const* NC_RZX_PLAYBACK = "RZX_PLAYBACK";                         // RZX playback started / finished / desync / stopped / failed (payload: RzxPlaybackPayload). Posted from RzxSession; finished and desync on the emulation thread
constexpr char const* NC_MEDIA_INSERTED = "MEDIA_INSERTED";                     // A medium was attached to a slot (payload: MediaSlotPayload). Posted from MediaManager on the thread that applied it
constexpr char const* NC_MEDIA_EJECTED = "MEDIA_EJECTED";                       // A medium was detached from a slot (payload: MediaSlotPayload)
constexpr char const* NC_MEDIA_DIRTY = "MEDIA_DIRTY";                           // A medium got its first unsaved change (payload: MediaSlotPayload, onRelease = what closing the emulator does with it); not repeated per write
constexpr char const* NC_MEDIA_CLEAN = "MEDIA_CLEAN";                           // A medium has no unsaved changes any more: saved, discarded, written back (payload: MediaSlotPayload). An eject posts NC_MEDIA_EJECTED instead
constexpr char const* NC_MEDIA_EXPORTED = "MEDIA_EXPORTED";                     // A medium was exported to a file (payload: MediaSlotPayload, _path = target)
constexpr char const* NC_MEDIA_SAVED = "MEDIA_SAVED";                           // A medium was saved; it now stands for that file (payload: MediaSlotPayload, path = the file)
constexpr char const* NC_CONTROLLER_CONNECTOR_CHANGED = "CONTROLLER_CONNECTOR_CHANGED"; // A device was plugged into or unplugged from a connector, or the connector list was rebuilt (payload: ControllerConnectorPayload). Posted from ControllerManager on the thread that applied it, after its lock is released
constexpr char const* NC_CONTROLLER_DEVICES_CHANGED = "CONTROLLER_DEVICES_CHANGED"; // The host input devices' value changed: a device arrived or left, its battery, notice, light, role or pin (no payload; process-wide). Posted by monitoring::HostDevices::Publish on the host input owner's thread
constexpr char const* NC_RECORDING_STATE = "RECORDING_STATE";                   // Recording started or stopped (payload: RecordingStatePayload). Posted from RecordingManager.
constexpr char const* NC_MEMORY_PAGE_CHANGED = "MEMORY_PAGE_CHANGED";           // RAM bank mapping changed (payload: MemoryPagePayload). Posted by Memory on bank switch.
constexpr char const* NC_ROM_PAGE_CHANGED = "ROM_PAGE_CHANGED";                 // ROM selection changed (payload: ROMPagePayload). Posted by Memory on ROM switch.
constexpr char const* NC_SCREEN_PAGE_CHANGED = "SCREEN_PAGE_CHANGED";           // Active screen changed: page 5 (normal) or page 7 (shadow) (payload: ScreenPagePayload). Posted by Screen.
constexpr char const* NC_AUDIO_ACTIVITY = "AUDIO_ACTIVITY";                     // Audio source activity changed (payload: AudioActivityPayload). Posted by SoundManager (AudioActivityIndicators): every frame while a source's LED was lit within the last second, once when that ends.

constexpr char const* NC_FILE_OPEN_REQUEST = "FILE_OPEN_REQUEST";               // File open request from emulator

constexpr char const* NC_BREAKPOINT_CHANGED = "BREAKPOINT_CHANGED";             // Breakpoints added, removed, or modified
constexpr char const* NC_LABEL_CHANGED = "LABEL_CHANGED";                       // Labels added, removed, or modified - payload: LabelsChangedPayload (the instance; none from a label manager without one)
constexpr char const* NC_ASM_SYNC = "ASM_SYNC";                                 // asm-synchronizer: the watched source changed, was built, or its assembler came / went (payload: AsmSyncPayload). Posted from the worker of AsmSyncService

constexpr char const* NC_CPU_FREQ_CHANGED = "CPU_FREQ_CHANGED";                 // CPU frequency changed (3.5/7.0/14.0 MHz) - payload: CPUFreqPayload
constexpr char const* NC_READOUTS_CHANGED = "READOUTS_CHANGED";                 // Published state a readout shows changed where no other notification says so: tape transport, write protect, the mixer, TTD session state, debug tools, analysis jobs, window settings, front-panel switches, recent files, settings (payload: ReadoutsChangedPayload; NotifyReadoutsChanged, readoutschanged.h). The control surfaces read their values on it instead of polling

// endregion </PER-EMULATOR-INSTANCE MessageCenter Notifications>

// endregion </Notification center events>

// region <Logging / Tracing data>

// High level modules
enum PlatformModulesEnum : uint8_t
{
    MODULE_NONE                 = 0,
    MODULE_CORE                 = 1,
    MODULE_Z80                  = 2,
    MODULE_MEMORY               = 3,
    MODULE_IO                   = 4,
    MODULE_DISK                 = 5,
    MODULE_VIDEO                = 6,
    MODULE_SOUND                = 7,
    MODULE_DMA                  = 8,
    MODULE_LOADER               = 9,
    MODULE_DEBUGGER             = 10,
    MODULE_DISASSEMBLER         = 11,
    MODULE_RECORDING            = 12,

    MODULE_ALL                  = 0xFF
};

enum PlatformCoreSubmodulesEnum : uint16_t
{
    SUBMODULE_CORE_NONE         = 0x0000,
    SUBMODULE_CORE_GENERIC      = 0x0001,
    SUBMODULE_CORE_CONFIG       = 0x0002,
    SUBMODULE_CORE_FILES        = 0x0004,
    SUBMODULE_CORE_COUNTERS     = 0x0008,
    SUBMODULE_CORE_MAINLOOP     = 0x0010,
    SUBMODULE_CORE_FEATURES     = 0x0020,

    SUBMODULE_CORE_ALL          = 0xFFFF
};

enum PlatformZ80SubmodulesEnum : uint16_t
{
    SUBMODULE_Z80_NONE          = 0x0000,
    SUBMODULE_Z80_GENERIC       = 0x0001,
    SUBMODULE_Z80_M1            = 0x0002,
    SUBMODULE_Z80_CALLS         = 0x0004,
    SUBMODULE_Z80_JUMPS         = 0x0008,
    SUBMODULE_Z80_INTERRUPTS    = 0x0010,
    SUBMODULE_Z80_BIT           = 0x0020,
    SUBMODULE_Z80_ARITHMETICS   = 0x0040,
    SUBMODULE_Z80_STACK         = 0x0080,
    SUBMODULE_Z80_REGISTERS     = 0x0100,
    SUBMODULE_Z80_IO            = 0x0200,

    SUBMODULE_Z80_ALL           = 0xFFFF,
};

enum PlatformMemorySubmodulesEnum : uint16_t
{
    SUBMODULE_MEM_NONE          = 0x0000,
    SUBMODULE_MEM_GENERIC       = 0x0001,
    SUBMODULE_MEM_ROM           = 0x0002,
    SUBMODULE_MEM_RAM           = 0x0004,

    SUBMODULE_MEM_ALL           = 0xFFFF
};

enum PlatformIOSubmodulesEnum: uint16_t
{
    SUBMODULE_IO_NONE           = 0x0000,
    SUBMODULE_IO_GENERIC        = 0x0001,
    SUBMODULE_IO_IN             = 0x0002,
    SUBMODULE_IO_OUT            = 0x0004,
    SUBMODULE_IO_KEYBOARD       = 0x0008,
    SUBMODULE_IO_TAPE           = 0x0010,
    SUBMODULE_IO_KEMPSTON_JOY   = 0x0020,
    SUBMODULE_IO_KEMPSTON_MOUSE = 0x0040,

    SUBMODULE_IO_ALL            = 0xFFFF
};

enum PlatformDiskSubmodulesEnum : uint16_t
{
    SUBMODULE_DISK_NONE         = 0x0000,
    SUBMODULE_DISK_GENERIC      = 0x0001,
    SUBMODULE_DISK_FDC          = 0x0002,
    SUBMODULE_DISK_HDD          = 0x0004,

    SUBMODULE_DISK_ALL          = 0xFFFF
};

enum PlatformSoundSubmodulesEnum : uint16_t
{
    SUBMODULE_SOUND_NONE            = 0x0000,
    SUBMODULE_SOUND_GENERIC         = 0x0001,
    SUBMODULE_SOUND_BEEPER          = 0x0002,
    SUBMODULE_SOUND_AY              = 0x0004,
    SUBMODULE_SOUND_TURBOSOUND      = 0x0008,
    SUBMODULE_SOUND_TURBOSOUNDFM    = 0x0010,
    SUBMODULE_SOUND_GS              = 0x0028,
    SUBMODULE_SOUND_MOONSOUND       = 0x0040,
    SUBMODULE_SOUND_SAA             = 0x0080,

    SUBMODULE_SOUND_ALL             = 0xFFFF
};

enum PlatformVideoSubmodulesEnum : uint16_t
{
    SUBMODULE_VIDEO_NONE        = 0x0000,
    SUBMODULE_VIDEO_GENERIC     = 0x0001,
    SUBMODULE_VIDEO_ULA         = 0x0002,
    SUBMODULE_VIDEO_ULAPLUS     = 0x0004,
    SUBMODULE_VIDEO_MISC        = 0x0008,
    SUBMODULE_VIDEO_NEXT        = 0x0010,
    SUBMODULE_VIDEO_PROFI       = 0x0020,
    SUBMODULE_VIDEO_ATM         = 0x0040,
    SUBMODULE_VIDEO_TSCONF      = 0x0080,

    SUBMODULE_VIDEO_ALL         = 0xFFFF
};

enum PlatformDMASubmodulesEnum : uint16_t
{
    SUBMODULE_DMA_NONE          = 0x0000,
    SUBMODULE_DMA_NEXT          = 0x0001,
    SUBMODULE_DMA_TSCONF        = 0x0002,

    SUBMODULE_DMA_ALL           = 0xFFFF
};

enum PlatformLoaderSubmodulesEnum : uint16_t
{
    SUBMODULE_LOADER_NONE       = 0x0000,
    SUBMODULE_LOADER_SNA        = 0x0001,
    SUBMODULE_LOADER_Z80        = 0x0002,
    SUBMODULE_LOADER_ZXP        = 0x0004,

    SUBMODULE_LOADER_ALL        = 0xFFFF
};

enum PlatformDebuggerSubmodulesEnum : uint16_t
{
    SUBMODULE_DEBUG_NONE         = 0x0000,
    SUBMODULE_DEBUG_GENERIC      = 0x0001,
    SUBMODULE_DEBUG_BREAKPOINTS  = 0x0002,
    SUBMODULE_DEBUG_LABELS       = 0x0004,
    SUBMODULE_DEBUG_WATCHES      = 0x0008,
    SUBMODULE_DEBUG_CPUTRACE     = 0x0010,
    SUBMODULE_DEBUG_MEMORYTRACE  = 0x0020,
    SUBMODULE_DEBUG_IOTRACE      = 0x0040,

    SUBMODULE_DEBUGGER_ALL          = 0xFFFF
};

enum PlatformDisassemblerSubmodulesEnum : uint16_t
{
    SUBMODULE_DISASSEMBLER_NONE     = 0x0000,
    SUBMODULE_DISASSEMBLER_CORE     = 0x0001,

    SUBMODULE_DISASSEMBLER_ALL      = 0xFFFF
};

enum PlatformRecordingSubmodulesEnum : uint16_t
{
    SUBMODULE_RECORDING_NONE        = 0x0000,
    SUBMODULE_RECORDING_MANAGER     = 0x0001,
    SUBMODULE_RECORDING_ENCODER     = 0x0002,

    SUBMODULE_RECORDING_ALL         = 0xFFFF
};

// endregion </Logging / Tracing data>

// region <CPU runtime>

// endregion </CPU runtime>

#undef PAGE_SIZE
const uint16_t PAGE_SIZE = 0x4000U;		// Spectrum memory page size is 16Kb (0x4000 or 16384)

const uint16_t MAX_RAM_PAGES = 256;     // 4Mb RAM
const uint16_t MAX_CACHE_PAGES = 4;     // 64K cache (the Sprinter's fast RAM)
const uint16_t MAX_MISC_PAGES = 1;      // trash page (to accomodate ROM writes and other garbage write operations)
const uint16_t MAX_ROM_PAGES = 128;     // 2Mb (ProfROM quadrant ladder)
const uint16_t ROM_QUADRANT_PAGES = 4;  // 64Kb ProfROM quadrant

#define GS4MB //0.37.0
#ifdef MOD_GSZ80
	#define MAX_GSROM_PAGES  32U      // 512Kb
	#ifdef GS4MB
		#define MAX_GSRAM_PAGES 256U     // for gs4mb
	#else
		#define MAX_GSRAM_PAGES 30U      // for gs512 (last 32k unusable)
	#endif
#else
	#define MAX_GSROM_PAGES 0
	#define MAX_GSRAM_PAGES 0
#endif

constexpr uint16_t MAX_PAGES = (MAX_RAM_PAGES + MAX_CACHE_PAGES + MAX_MISC_PAGES + MAX_ROM_PAGES);
constexpr uint16_t MAX_PERIPHERAL_PAGES = (MAX_GSRAM_PAGES + MAX_GSROM_PAGES);

const size_t RAM_OFFSET = 0;
constexpr size_t CACHE_OFFSET = RAM_OFFSET + MAX_RAM_PAGES * PAGE_SIZE;
constexpr size_t MISC_OFFSET = CACHE_OFFSET + MAX_CACHE_PAGES * PAGE_SIZE;
constexpr size_t ROM_OFFSET = MISC_OFFSET + MAX_MISC_PAGES * PAGE_SIZE;

// Special memory page to collect writes to ROM
constexpr size_t TRASH_MEMORY_OFFSET =  MISC_OFFSET;

// Byte-size for RGBA pixel
#define RGBA_SIZE 4

#ifdef MOD_GSZ80
	#define ROM_GS_M    (ROM_BASE_M + MAX_ROM_PAGES * PAGE)
	#define GSRAM_M     (ROM_GS_M + MAX_GSROM_PAGES * PAGE)
#endif

enum IDE_SCHEME
{
	IDE_NONE = 0,
	IDE_ATM,
	IDE_NEMO, IDE_NEMO_A8, IDE_NEMO_DIVIDE,
	IDE_SMUC,
	IDE_PROFI,
	IDE_DIVIDE,
	IDE_SPRINTER,	// Sprinter Sp2000: two channels behind the PLD port table (codes #20-#2B)
};

enum MOUSE_WHEEL_MODE { MOUSE_WHEEL_NONE, MOUSE_WHEEL_KEYBOARD, MOUSE_WHEEL_KEMPSTON }; //0.36.6 from 0.35b2

/// [INPUT] Mouse= (Kempston Mouse design §7.4). AY mouse is not emulated.
enum MOUSE_TYPE { MOUSE_TYPE_NONE = 0, MOUSE_TYPE_KEMPSTON = 1, MOUSE_TYPE_AY = 2 };

enum MEM_MODEL : uint8_t
{
	MM_PENTAGON = 0,    	// Pentagon 128/256/512/1024K
	MM_SPECTRUM48,          // Spectrum 48K
	MM_SPECTRUM128,         // Spectrum 128K
    MM_PLUS3,   			// ZX Spectrum +3 (uPD765A floppy controller)
	MM_TSL,		    		// TSConf
	MM_ATM3,    			// ATM Turbo 3.0
	MM_ATM710,  			// ATM Turbo 7.1.0
	MM_ATM450,  			// ATM Turbo 4.5.0 (512/1024)
	MM_PROFI,   			// Profi v5 (Kondor 5.0x boards): palette, extended ports, RTC, IDE; 1024K
	MM_SCORP,   			// Scorpion ZS256
	MM_PROFSCORP,   		// Scorpion ZS256 + ProfROM
	MM_GMX, 				// GMX
	MM_KAY,     			// Kay 1024
	MM_QUORUM,  			// Quorum
	MM_LSY256,  			// LSY256
	MM_PHOENIX,             // Phoenix
	MM_NEXT,                // ZX Next
	MM_PLUS2,               // ZX Spectrum +2 (grey): 128K hardware, Amstrad ROM
	MM_PLUS2A,              // ZX Spectrum +2A (black): +3 hardware without the floppy controller
	MM_SPRINTER,            // Peters Plus Sprinter Sp2000 (PLD port table, Z84C15, 21 MHz turbo)
	MM_PROFI3,              // Profi v3 (Kramis / TOO "Profi" 3.x boards): monochrome hi-res, no extended ports; 512K
	MM_P2666,               // Pentagon 2.666 LE (koe, 2025): Pentagon-1024 + ATM2 / BaseConf shadow ports, 2 MB, 3.5/14/28 MHz
	N_MM_MODELS             // <End of enumeration>
};

/// Either Profi board (v3 = MM_PROFI3, v5 = MM_PROFI). What the two share - the #7FFD / #DFFD paging, the DOS
/// latch, the SYS ROM, the hi-res raster - keys on this; what differs between them is in ProfiBoard
/// (ports/models/profiboard.h). Design: docs/inprogress/2026-10-01-profi-v3-v5/design.md section 2
inline constexpr bool IsProfiModel(MEM_MODEL model)
{
	return model == MM_PROFI || model == MM_PROFI3;
}

/// The machines built on the Scorpion ZS-256 host board: the base board, the ProfROM board and the GMX card in its
/// CPU socket. What they share - the #7FFD / #1FFD paging, the DD50 Magic trigger, the Beta128, the SMUC - keys on
/// this. Design: docs/inprogress/2026-10-07-gmx/design.md section 3
inline constexpr bool IsScorpionModel(MEM_MODEL model)
{
	return model == MM_SCORP || model == MM_PROFSCORP || model == MM_GMX;
}

const int RAM_48 = 48, RAM_128 = 128, RAM_256 = 256, RAM_512 = 512, RAM_1024 = 1024, RAM_2048 = 2048, RAM_4096 = 4096;

/// A setting another thread switches while the machine runs (WebAPI, CLI, GUI) and the loop reads once a frame.
/// Relaxed: the reader needs the value, not an ordering; it costs what a plain bool costs. Copyable, so CONFIG
/// keeps its value semantics
class LiveFlag
{
public:
	LiveFlag(bool value = false) : _value(value) {}
	LiveFlag(const LiveFlag& other) : _value(other.Get()) {}
	LiveFlag& operator=(const LiveFlag& other) { Set(other.Get()); return *this; }
	LiveFlag& operator=(bool value) { Set(value); return *this; }
	operator bool() const { return Get(); }

	bool Get() const { return _value.load(std::memory_order_relaxed); }
	void Set(bool value) { _value.store(value, std::memory_order_relaxed); }

private:
	std::atomic<bool> _value;
};

/// LiveFlag's number: a setting another thread changes while the machine runs, read where it is used
class LiveInt
{
public:
	LiveInt(int value = 0) : _value(value) {}
	LiveInt(const LiveInt& other) : _value(other.Get()) {}
	LiveInt& operator=(const LiveInt& other) { Set(other.Get()); return *this; }
	LiveInt& operator=(int value) { Set(value); return *this; }
	operator int() const { return Get(); }

	int Get() const { return _value.load(std::memory_order_relaxed); }
	void Set(int value) { _value.store(value, std::memory_order_relaxed); }

private:
	std::atomic<int> _value;
};

struct TMemModel
{
	const char *FullName;
	const char *ShortName;
	MEM_MODEL Model;
	unsigned defaultRAM;
	unsigned AvailRAMs;
};

typedef void(*VOID_FUNC)(void);

struct BORDSIZE
{
	const char *name;
	const uint32_t x;
	const uint32_t y;
	const uint32_t xsize;
	const uint32_t ysize;
};

typedef void(*RENDER_FUNC)(uint8_t *, uint32_t);
struct RENDER
{
	const char *name;	// displayed on config GUI
	RENDER_FUNC func;	// called function
	const char *nick;	// used in *.ini
	unsigned flags;		// used 
};

typedef void(*DRIVER_FUNC)(void);
struct DRIVER
{
	const char *name;	// displayed on config GUI
	DRIVER_FUNC func;	// called function
	const char *nick;	// used in *.ini
	unsigned flags;		// used 
};

typedef void(*DRAWER_FUNC)(int);
struct DRAWER
{
	DRAWER_FUNC func;
};

/// One IDE unit as the machine's config sets it up ([HDD] CHSn, CDn). The
/// medium (ImageN, HDnRO) is in the media set: MediaConfig
struct IDE_CONFIG
{
	unsigned c = 0, h = 0, s = 0;	// geometry; 0/0/0: from the image header, else from its size
	uint8_t cd = 0;					// 1: the unit is an ATAPI CD-ROM drive (auto for an .iso image)
	uint8_t cf = 0;					// 1: a disk unit is a CompactFlash card on an IDE adapter (CFA IDENTIFY, 8-bit mode)
};

enum RSM_MODE
{
	RSM_SIMPLE, RSM_FIR0, RSM_FIR1, RSM_FIR2
};

enum SSHOT_FORMAT
{
	SS_SCR = 0, SS_BMP = 1, SS_PNG = 2, SS_GIF = 3, SS_LAST
};

enum ULAPLUS
{
	UPLS_TYPE1 = 0,
	UPLS_TYPE2,
	UPLS_NONE
};

/// TurboSound slot device kind ([SOUND] TurboSound, TSFM design §3.1).
/// AY = legacy two-AY pair (default), FM = TSFM (TurboSound FM, YM2203),
/// None = no sound chip in the slot at all (a bare 48K: the AY ports are not
/// decoded and the program reads the floating bus).
/// Read once at config load - no runtime switching; a change needs a new
/// emulator instance.
enum class TurboSoundKind : uint8_t
{
	AY,
	FM,
	None,
	Single	// one AY, no TurboSound chip switch (the Sprinter's PLD AY: writes of #FE / #FF to #FFFD select no register)
};

/// RAM contents when a machine is created ([MISC] RAMPowerOn).
/// Random = noise in RAM pages 5 and 7 (the screen and the shadow screen),
/// the way real DRAM powers up; every other page is zero. Zero = every RAM
/// page of the configuration reads 0, so the machine does not depend on
/// anything outside it (tests, benchmarks, reproducible automation runs).
/// Read once when the machine is created.
enum class RamPowerOn : uint8_t
{
	Random,
	Zero
};

/// The Scorpion Turbo+ board's logic chip firmware ([MISC] ScorpionTurboLogic). Both originals were posted for the
/// green SC15 board and differ (docs/inprogress/2026-09-29-machine-waits/research-scorpion-turbo.md section 4):
/// SC151 adds one wait to every opcode fetch from RAM in turbo, two to every I/O cycle, and has Even M1 at 3.5 MHz;
/// SC153 waits only for the memory slot on fetches too, adds one T per I/O cycle and has no Even M1
enum class ScorpionTurboLogic : uint8_t
{
	SC151,
	SC153
};

/// General Sound emulation kind ([SOUND] GSType, GS design §5.1).
/// Z80 = LLE coprocessor card (dedicated 12 MHz Z80 + 4xDAC),
/// LW = lightweight in-tree mod player (HLE, no coprocessor - the BASS
/// replacement, design: docs/inprogress/2026-09-19-general-sound),
/// BASS = legacy UnrealSpeccy HLE mode (deprecated alias of LW at parse
/// time - no BASS library is linked in this tree), NGS = NeoGS FPGA card
/// (SoundChip_NeoGS, neogs-tdd.md),
/// NONE (default) = no GS card fitted.
/// Read once at config load; a change needs a new emulator instance.
enum class GSTypeKind : uint8_t
{
	NONE,
	Z80,
	BASS,
	LW,
	NGS
};

/// NeoGS MP3 decoder chip ([NGS] MP3Support, neogs-tdd.md §5.6):
/// None = no decoder fitted (DREQ reads 0, SCI reads #FFFF - players that
/// poll DREQ wait forever, as on a board without the chip), Stub = the chip
/// answers (DREQ 1, version bits) but plays silence, Software = full decoding.
enum class NGSMP3SupportKind : uint8_t
{
	None,
	Stub,
	Software
};

/// NeoGS card settings ([NGS] section, neogs-tdd.md §6)
struct NeoGSConfig
{
	enum class Fpga : uint8_t { Current, D };               // board revision (§3.12)
	enum class Boot : uint8_t { Loader, Direct };           // §4.2
	enum class WriteMode : uint8_t { Session, Persist, Off }; // SD card and flash writes
	enum class SDType : uint8_t { Auto, SDSC, SDHC };        // §5.5
	enum class Mp3Chip : uint8_t { VS1001, VS1011 };         // §5.6
	enum class FlashId : uint8_t { ST, AMD };                // §3.8: 20/E2 or 01/A4

	char flashPath[FILENAME_MAX] = "rom/neogs/full_ngs.rom";
	FlashId flashId = FlashId::ST;
	Fpga fpga = Fpga::Current;
	unsigned ramKB = 4096;                                  // 2048 | 4096
	Boot boot = Boot::Loader;
	unsigned bootDelayMs = 0;
	char sdCardPath[FILENAME_MAX] = {};                     // bare contexts only; a machine's card is the media manager's slot sd.ngs
	SDType sdType = SDType::Auto;
	bool sdWriteProtect = false;                            // SSTAT switch bit only
	WriteMode sdWrite = WriteMode::Session;
	NGSMP3SupportKind mp3Support = NGSMP3SupportKind::Software;
	Mp3Chip mp3Chip = Mp3Chip::VS1001;
	double mp3Gain = 1.0;
	WriteMode flashWrite = WriteMode::Session;
	enum class ZxDmaWatch : uint8_t { Selected, Always };  // neogs-zxdma-design.md §5.4, §5.5.3
	ZxDmaWatch zxDmaWatch = ZxDmaWatch::Selected;
	unsigned zxDmaWatchFrames = 5;
	unsigned volume = 8000;                                 // same 0-8192 scale as [SOUND] GSVol
	/// How the DAC channels reach the two sides (a listening choice, not
	/// hardware): Separated = as on the board (hard left/right), GS = 50%
	/// cross-feed like the classic GS board, Mono = both sides the same
	enum class StereoMode : uint8_t { Separated, GS, Mono };
	StereoMode stereoMode = StereoMode::Separated;
};

struct zxkeymap;

/// CONFIG::even_M1 bits: the clock an opcode fetch from RAM that starts on an odd T-state waits one T at. The
/// Scorpion SC15.1 logic: at 3.5 MHz only (its turbo bypasses the wait). The GMX card's own logic: at 7 MHz only
/// (GMX design 2.6, Q21: the host WAIT is cut, the card's DRAM slot holds turbo fetches from RAM)
constexpr uint8_t EVEN_M1_NORMAL = 0x01;
constexpr uint8_t EVEN_M1_TURBO = 0x02;

struct CONFIG
{
	unsigned t_line;	// t-states per line
	unsigned frame;		// t-states per frame

	/// Real-time duration of one frame in microseconds, derived from `frame`
	/// via CalculateFrameDurationUs() during config load. Used by MainLoop as
	/// the frame pacing timeout when the audio callback is not driving pacing.
	/// Anyone mutating `frame` directly must recalculate this field as well.
	unsigned frame_duration_us = 20000;
	uint8_t intfq;		// INT interrupt frequency (in Hz). Typically 50Hz
	unsigned intstart;	// INT pulse start position (delay in clock cycles)
	unsigned intlen;	// Duration of INT signal (for Z80) in clock cycles. Should be no less than 23, since some IX/IY instructions take so long to execute and interrupt is handled only at the end of such instruction execution
	unsigned nopaper;	// Hide paper

	unsigned render, driver, fontsize;

	unsigned soundbuffer, refresh;

	uint8_t flashcolor, noflic, fast_sl, alt_nf;
	uint8_t frameskip, frameskipmax;
	uint8_t flip, fullscr;

	uint8_t lockmouse;
	uint8_t detect_video;
	uint8_t ulaplus;
	uint8_t tape_autostart;
	SSHOT_FORMAT scrshot;
	char scrshot_path[FILENAME_MAX];

	uint8_t ch_size;
	uint8_t EFF7_mask;
	uint8_t reset_rom;
	uint8_t use_romset = false;
	uint8_t spg_mem_init;

	uint8_t updateb, bordersize;
	unsigned framex;
	unsigned framexsize;
	unsigned framey;
	unsigned frameysize;
	uint8_t even_M1, border_4T;  // even_M1: EVEN_M1_* bits, the clocks the Even M1 wait acts at (z80.cpp)

	uint8_t floatbus, floatdos;
	
	/// Speed multiplier: 1x (default), 2x, 4x, 8x, or 16x
	/// Multiplies the number of t-states executed per frame
	uint8_t speed_multiplier = 1;

	/// Turbo/Max speed mode - runs emulation as fast as possible
	/// When enabled, disables audio synchronization for maximum performance
	LiveFlag turbo_mode = false;

	/// Generate audio samples even in turbo mode
	/// Useful for video capture or when recording while in turbo mode
	/// Audio will play at increased pitch due to faster execution
	LiveFlag turbo_mode_audio = false;

	int modem_port; //, modem_scheme;
	int zifi_port;
	uint8_t fdd_noise;				// Mix FDD disk rotation and positioning noise to sound channel(s)

	bool trdos_present;			// Enable Beta128 disk interface (TR-DOS)
	bool snapshot_switch_model = false;	// [SNAPSHOT] SwitchModel=: an SZX saved on another model replaces the machine (automation default: refuse)
	uint8_t trdos_interleave;
	bool trdos_traps;			// Use TR-DOS traps
	bool wd93_nodelay;			// Don't emulate WD1793 / VG93 controller delays
	int8_t fdcTurboVg = -1;		// [Beta128] TurboVG=: -1 machine default, 0 fixed 1 MHz, 1 turbo VG (STEP -> 2 MHz, DRQ -> 1 MHz)
	uint8_t trdos_wp[4];

	uint8_t cache;
	uint8_t cmos;
	uint8_t smuc;
	uint8_t ula_preset;

	uint8_t gs_type;
	uint8_t pixelscroll;
	uint8_t sleepidle;
	uint8_t rsrvd1_;
	uint8_t ConfirmExit;

	uint8_t highpriority;
	uint8_t videoscale;

	MEM_MODEL mem_model;
	uint32_t ramsize;
	uint32_t romsize;
	RamPowerOn ramPowerOn = RamPowerOn::Random;	// [MISC] RAMPowerOn: RAM contents at creation
	ScorpionTurboLogic scorpionTurboLogic = ScorpionTurboLogic::SC151;	// [MISC] ScorpionTurboLogic (Scorpion models)
	/// [SMUC] Isa / IsaBase / IsaIrq / IsaPeer: the card in the SMUC's ISA-8 slot (a Scorpion with [HDD] Scheme=SMUC):
	/// NONE (default) | MODEM | DUAL16552 (sprinterisa::CardKind; the same card models as the Sprinter's slots)
	sprinterisa::SlotConfig smucIsa{};

	IDE_SCHEME ide_scheme;			// [HDD] Scheme: the machine's IDE board (implementation-plan.md D8)
	uint8_t ide_stall = 1;			// [HDD] IdeStall: TS-Conf's CPU stall on an IDE bus cycle (1 = on, the default, as the RTL; 0 = bypass)
	uint8_t ts_vdac = 0;			// [MISC] TS_VDAC / TS_VDAC2: TS-Conf firmware build's video DAC = its STATUS VDAC_VER: 0 none (PWM), 1 / 2 / 3 = 3 / 4 / 5 bit, 7 = VDAC2
	char vdac2_capture_path[FILENAME_MAX] = {};	// [VDAC2] CaptureFile: write the FT812's bus traffic as an .evr replay stream (vdac2-test-corpus.md §4); empty = off
	uint8_t vdac2_line_budget_margin = 10;	// [VDAC2] LineBudgetMargin: the soft line budget, percent below HCYCLE x PCLK (0..50; line-budget-model.md)
	bool vdac2_ft_draw_thread = true;	// [VDAC2] FtDrawThread: the FT812's drawing on its renderer thread (same picture)
	uint8_t vdac2_ft_draw_threads = 1;	// [VDAC2] FtDrawThreads: threads drawing the FT812's lines (EveSetDrawThreads); 0 = by the host's cores
	bool vdac2_ft_gpu = true;		// [VDAC2] FtGpu: the FT812's lines drawn on the GPU where they can (EveSetGpuDrawing; same picture, the CPU otherwise)
	char vdac2_rom_path[FILENAME_MAX] = "rom/ft81x.rom";	// [VDAC2] RomImage: the FT812's ROM fonts (FT81x ROM 0x1E0000-0x2FFFFF, extracted by tools/machines/tsconf/vdac2/)
	bool ts_vdac4 = false;			// [MISC] TS_VDAC4: the VDAC4 board on the VDAC2 firmware build (ts_vdac = 7): Tang FPGA (FT812 core) + ESP32-S3 (docs/inprogress/2026-11-15-tsconf-vdac4/design.md §4)
	uint8_t vdac4_ramg_mb = 2;		// [VDAC4] RamG: RAM_G at power-on, 2 or 3 (MB); the ESP / apps switch it through FT_CFG
	uint16_t vdac4_esp_boot_ms = 400;	// [VDAC4] EspBootMs: ESP boot after power-on (it arms the Tang then)
	uint16_t vdac4_load_delay_ms = 174;	// [VDAC4] LoadDelayMs: Tang slot switch to the FT812 core
	uint16_t vdac4_esp_mhz = 240;		// [VDAC4] EspMhz: ESP core clock (one instruction per cycle)
	bool vdac4_esp_thread = true;		// [VDAC4] EspThread: the ESP app's jobs on a worker thread (same results either way)
	bool vdac4_ft_thread = false;		// [VDAC4] FtThread: the Tang / FT812 work of the ESP's jobs on a thread of its own
	bool vdac4_ft_draw_thread = true;	// [VDAC4] FtDrawThread: the FT812's drawing on its renderer thread (same picture)
	uint8_t vdac4_ft_draw_threads = 1;	// [VDAC4] FtDrawThreads: threads drawing the FT812's lines (EveSetDrawThreads); 0 = by the host's cores
	uint8_t vdac4_esp_latency_ms = 4;	// [VDAC4] EspLatencyMs: 1..16 ms the app's outputs reach the firmware after its job
	char vdac4_esp_cache[FILENAME_MAX] = {};	// [VDAC4] EspCache: ESP module cache directory; empty = <data dir>/vdac4/zm
	char vdac4_esp_log[FILENAME_MAX] = {};		// [VDAC4] EspLog: ESP app log file; empty = off
	IDE_CONFIG ide[4];				// ide0 master, slave; ide1 master, slave (a second channel: IDE_SPRINTER only)

	uint32_t sd_delay;

	uint8_t soundfilter; //Alone Coder (IDC_SOUNDFILTER)
	uint8_t RejectDC;

	/// Lip-sync trim in milliseconds ([VIDEO] LipSyncOffsetMs, -200..200): added to every frame's target time, the
	/// time its sound is heard (frame presenter design, section 3). Positive = the picture later. Set at run time
	/// (automation's lip_sync_offset_ms), read per latch
	LiveInt lipSyncOffsetMs = 0;
	/// How the native presenter shows the frames ([VIDEO] PresentPolicy: auto | vrr | vsync; a PresentPolicy)
	uint8_t presentPolicy = 0;
	/// The display's refresh rate while the emulator is active ([VIDEO] DisplayRate: keep | match; a DisplayRate)
	uint8_t displayRate = 0;
	/// The picture between two frames on a fixed display ([VIDEO] SmoothMotion: off | blend | interpolate; a
	/// smoothmotion::Mode). Off: the frame due (frame presenter design, sections 4.3-4.5)
	uint8_t smoothMotion = 0;
	/// Where the screen's effects run ([VIDEO] EffectsDevice: gpu | cpu): the GPU screen's passes, or the CPU reference
	/// (the same bits). The software screen is always the CPU
	bool effectsOnCpu = false;

	struct
	{
		unsigned fq, ayfq;

		/// Core audio rate from [SOUND] CoreRate (multirate plan phase 6):
		/// one of 44100/48000/88200/96000/176400/192000, or 0 = auto.
		/// Decides the core rate ONLY while no audio device is attached
		/// (headless runs); a connected device always outranks it at runtime
		/// (SoundManager::targetCoreRate: pin > device > this > 44100).
		unsigned coreRate;

		/// Which device occupies the TurboSound slot ([SOUND] TurboSound,
		/// TSFM design §3.1): AY = legacy two-AY pair (default), FM = TSFM,
		/// None = slot empty (no AY at all).
		TurboSoundKind turboSoundKind = TurboSoundKind::AY;

		/// Which GS (General Sound) emulation runs ([SOUND] GSType, GS design
		/// §5.1): Z80 = LLE coprocessor card, BASS = legacy HLE (parsed but
		/// not emulated - no device), NONE = no GS card (default).
		GSTypeKind gsTypeKind = GSTypeKind::NONE;

		/// Classic GS card RAM size in KB ([SOUND] GSRamSize): 128 (stock,
		/// default - the fast POST keeps scorpion-family fastdisk boots past
		/// their 0x7E idle-signature probe), 256/512 for expansion cards
		/// required by some games (Nether Earth GS needs 512). Clamped to
		/// 128-512 at parse; a change needs a new emulator instance.
		unsigned gsRamKB = 128;

		/// YM2203 FM loudness trim in dB relative to the measured hardware level
		/// ([SOUND] TSFM_FmLevelDb; 0 = the real board)
		double tsfmFmTrimDb = 0.0;

		/// Anti-alias decimator tier for the TurboSound-slot devices
		/// ([SOUND] DecimatorQuality): false = Reference (96 taps at the SSG
		/// rate, Kaiser beta 5, ~56 dB stopband), true = HighFidelity (192
		/// taps, beta 9, ~90 dB). Read at sound-stack construction
		bool decimatorHighFidelity = false;

		/// AY / SSG tone voicing ([SOUND] AYVoicing = classic (default) |
		/// headphones | flat | warm | tv | small_speaker; alias
		/// legacy = classic): the fixed EQ after the chip model, before punch
		/// (FilterVoicing, docs/inprogress/2026-09-25-ay-tone-voicing). The
		/// default for a new sound stack; runtime changes (GUI, automation)
		/// go through SoundManager::setAYVoicing and are not written back
		FilterVoicing::Preset ayVoicing = FilterVoicing::DEFAULT_PRESET;

		/// AY / SSG stereo layout ([AY] Stereo = ABC (default) | ACB | MONO):
		/// applied to every AY and TSFM SSG chip of the machine when the sound
		/// stack is built; runtime changes (GUI, automation) are not written back
		AYStereoMode ayStereo = AYStereoMode::ABC;

		int covoxFB, covoxDD, sd, saa1099, moonsound;
		/// The SounDrive card's port set (ZX-bus slots `soundrive` option `mode`): 0 both (the emulator decode, the
		/// legacy SD=1), 1 mode 1 (#0F / #1F / #4F / #5F), 2 mode 2 (#F1 / #F3 / #F9 / #FB)
		uint8_t sdMode = 0;
		int beeper_vol, micout_vol, micin_vol, ay_vol, aydig_vol;
		int gs_vol, bass_vol, moonsound_vol;
		VOID_FUNC do_sound;
		/// [SOUND] Enabled (1): 0 creates the instance with the feature `sound` off - no synthesis, the chips' state
		/// still tracked (SoundManager::handleFrameStart). 1 leaves the feature as it is. Read when the instance is
		/// created (Emulator::Init), after the caller's config override
		uint8_t enabled;
		uint8_t gsreset, dsprimary;
		uint8_t ay_chip, ay_scheme, ay_stereo, ay_vols, ay_samples;
		unsigned ay_stereo_tab[6], ay_voltab[32];
	} sound;

	/// [MOONSOUND] section - MoonSound (ZXM-MoonSound / YMF278B / OPL4) card
	/// options. The enable flag and volume are the legacy [SOUND] MoonSound /
	/// MoonSoundVol keys (sound.moonsound / sound.moonsound_vol); everything
	/// else lives here. All fields are always assigned during config parsing.
	struct
	{
		/// Wave ROM image, path relative to the ROM directory. Empty = no
		/// image: the device runs with a zero-filled ROM region (D10).
		char waveRom[FILENAME_MAX];
		/// Sample RAM in KiB, 0..1024 (ZXM-MoonSound carries 2 x 512 KiB)
		unsigned ramSizeKb;
		/// 1 = hifi (twin-grid, band-limited FM; ini default), 0 = authentic (HoldDrop reducer)
		uint8_t renderMode;
		/// 0 = reference, 1 = highfidelity (resampler FIR length)
		uint8_t quality;
		/// 0 = off, 1 = pcm (wave-side preset), 2 = both
		uint8_t punch;
		/// 1 = enable the YAC513 + LF347 board output filter model
		uint8_t boardAnalog;
	} moonsound;

	/// [NETWORK] section - network adapters (network adapters TDD §8,
	/// docs/inprogress/2026-09-30-nedoos-integration/tdd-network.md). All
	/// fields are always assigned during config parsing.
	struct
	{
		/// Cards on the ZX-Bus (networkspec::kCard*): bit 0 ZXNETUSB (W5300), bit 1 ZX-WiFi
		uint8_t card;
		/// 1 = the virtual network reaches the host network; 0 = internal only
		/// (DHCP, hosts table, gateway ping): hermetic tests, offline use
		uint8_t hostAccess;
		/// 0 = answer DNS from the host resolver, 1 = pass queries as plain UDP
		uint8_t dnsPass;
		/// Hosts table: "name=a.b.c.d,name=a.b.c.d" (',': ';' starts an INI comment)
		char hosts[1024];
		/// Guest servers: "tcp:<hostport>:<guestport>,..."
		char forwards[256];
		/// [NETWORK] RemoteAccess: 1 (default) = the host listeners of guest servers bind 0.0.0.0 (every
		/// interface: other computers on the LAN can connect); 0 = 127.0.0.1 (this computer only)
		uint8_t remoteAccess;
		/// TCP connect timeout on the host, ms
		unsigned connectTimeoutMs;
		/// What the machine's own serial port is connected to (TDD §7.2; ZX-Evo:
		/// the AVR's 16550): NONE | LOOPBACK | PLUG | TCP:<host>:<port> |
		/// SERIAL:<device>[,<baud>] | ESPNET | AT (ComPortSpec::Parse). Empty = NONE
		char comPort[256];
		/// The machine's second serial port (the Next's UART 1, the Raspberry Pi's): ComPortSpec like comPort; empty = NONE
		char comPort2[256];
		/// What is plugged into the Next's joystick connector for its UART mode (NR #0B): ComPortSpec like comPort; empty = NONE
		char comPortJoy[256];
		/// What the ZX-WiFi card's 16550 is wired to: its ESP module's firmware
		/// (AT | ESPNET), or another ComPortSpec value. Empty = AT
		char zxWifi[256];
		/// What the ATM2IOESP card's 16550 is wired to (ATM Turbo 2+ INTERNAL I/O
		/// connector, Card=ATM2IOESP): ComPortSpec, empty = AT (its shipped firmware)
		char atm2IoEsp[256];
		/// The card's bus address (#FB latch): #F0 (Rev 1.5 / 2.0 default) or #F8
		/// (Rev 1.0); its 16550 answers base .. base + 7
		uint8_t atm2IoEspAddress;
		/// What the TS AVR firmware's ZiFi UART (TS-Conf; ZX-Evo with a TS-Labs AVR firmware) is wired to:
		/// ComPortSpec, empty = NONE (no ZiFi board). AT = the original ZiFi (an ESP-01 with Espressif's AT)
		char zifi[256];
		/// 1 = a SERIAL: device gets the ZX's RTS / DTR and reports its CTS / DSR / RI / DCD;
		/// 0 (default) = its lines are left alone (USB ESP boards wire RTS / DTR to reset / boot)
		uint8_t comModemLines;
		/// ESP module of ComPort=ESPNET / AT (EspModule::Firmware): 0 = ESP32 (8 sockets, AT 2.2.0), 1 = ESP8266
		/// (4 sockets, NonOS AT 1.7.4), 2 = ESP8266 ESP-AT 2.2.1, 3 = ESP8266 ESP-AT 2.2.2. The SprinterESP card's
		/// ESP-12F takes an ESP8266 value from here, else 2.2.2 (the Sprinter ESP Network Kit's firmware)
		uint8_t espChip;
		/// The Hayes modem's phone book (ComPortSpec MODEM, any serial port): "<number>=<host>[:<port>],..." (','
		/// separates: ';' starts an INI comment); a number dialed with ATDT is looked up by its digits
		char modemPhonebook[512];
		/// [NETWORK] EthernetMode: how the frame-level cards (NE2000, 3C509B) reach the host - 0 NAT (the gateway's
		/// router, no admin rights), 1 BRIDGE (frames on the host adapter BridgeAdapter=, network SN6)
		uint8_t ethernetMode;
		char bridgeAdapter[128];   ///< [NETWORK] BridgeAdapter: the host adapter for BRIDGE ("en0", "eth0", ...)
		/// [NETWORK] TrafficStream: the live pcapng stream of the traffic tap for Wireshark (network #91 T3) - -1 off
		/// (default), 0 on a free port, else that TCP port
		int32_t trafficStreamPort;
	} network;

	struct
	{
		unsigned firenum;
		uint8_t altlock, fire, firedelay;
		uint8_t paste_hold, paste_release, paste_newline;
		uint8_t mouse, mouseswap, kjoy, keymatrix, joymouse;
		uint8_t keybpcmode;
		char mousescale;
		uint8_t mousewheel; // enum MOUSE_WHEEL_MODE //0.36.6 from 0.35b2
		bool mouseConfigured; // [INPUT] Mouse= was parsed (false: no ini - device stays fitted)
		/// [INPUT] MouseReleaseKey=: the key that releases a captured host mouse, as
		/// key-sequence text naming physical keys ("Ctrl+Esc": the Control key, macOS
		/// included). Empty = the front end's default, Ctrl+Esc
		char mouseReleaseKey[32];
		/// Kempston joystick: [INPUT] Joystick=KEMPSTON|NONE (1 = fitted) and JoystickKeys= (button:key list).
		/// joystickConfigured / joystickKeysConfigured are false without an ini: the device stays fitted and
		/// the default keypad bindings apply; an empty JoystickKeys= is configured and disables the keys
		uint8_t joystick;
		bool joystickConfigured;
		bool joystickKeysConfigured;
		char joystickKeys[160];
		/// [INPUT] HostKeyboard= AUTO | MATRIX | PS2 | BOTH (Keyboard::ParseHostRoute)
		char hostKeyboard[16];
		zxkeymap *active_zxk;
		unsigned JoyId;
	} input;

	struct
	{
		uint8_t enabled;
		uint8_t status;
		uint8_t flash_ay_kbd;
		uint8_t perf_t;
		uint8_t reserved1;
		unsigned bandBpp;
#define NUM_LEDS 7
		unsigned ay;
		unsigned perf;
		unsigned load;
		unsigned input;
		unsigned time;
		unsigned osw;
		unsigned memband;
	} led;

	struct
	{
		uint8_t mem_swap;
		uint8_t xt_kbd;
		uint8_t reserved1;
		// ZX-Evo BaseConf FPGA variant ([EVO] Fpga=): 0 = current "trdemu" tree
		// (readback on #xxBD, #13BD virtual-drive mask), 1 = frozen legacy tree
		// (readback on #xxBE, breakpoint writes on #xxBD)
		uint8_t evo_legacy_fpga;
		// ZX-Evo AVR firmware ([EVO] Avr=): Uart16550::AvrFirmware - the COM
		// port's emulation differs between NedoPC and TS-Labs releases
		uint8_t evo_avr;
		// ATM Turbo 2+ keyboard controller ([ATM] Kbc=): Atm2Kbc::Firmware
		uint8_t kbc_firmware;
		// Its image instead of the preset's ([ROM] ATM2KBC=); empty = the preset's
		char kbc_rom_path[FILENAME_MAX];
		// ZX-Evo AVR battery-backed NVRAM + EEPROM image ([EVO] NvramFile=);
		// empty = kept for the session only
		char evo_nvram_path[FILENAME_MAX];
		// TS-Conf: the TS-BIOS settings a machine starts with when no NVRAM file
		// gives them ([EVO] TsBiosNvram=): 1 = SDBOOT, "Reset to: BD boot.$c" (the
		// BIOS boots Wild Commander from the SD card); 0 = SETUP, blank cells (the
		// BIOS opens its Setup Utility)
		uint8_t ts_bios_sd_boot = 1;
		// ZX-Evo BaseConf: the EVO Reset Service settings a machine starts with when no NVRAM file gives them
		// ([EVO] ErsNvram=): 1 = FLOPPY, the ERS defaults with its virtual drive on D, so a disk in drive A boots
		// ("TR-DOS boot"); 0 = BLANK, blank cells (the ERS writes its own defaults: virtual drive A, which hides
		// drive A)
		uint8_t ers_floppy_boot = 1;
	} atm;

	// Profi RTC battery-backed cells image ([PROFI] NvramFile=); empty = kept
	// for the session only
	char profi_nvram_path[FILENAME_MAX];
	// SMUC clock cells + serial EEPROM image ([SMUC] NvramFile=); empty = kept for the session only
	char smuc_nvram_path[FILENAME_MAX];
	// [SMUC] NvramInitial=: the image a board without a saved one starts from (read only; relative to the config
	// file); empty = blank cells and EEPROM
	char smuc_nvram_initial_path[FILENAME_MAX];

	// Sprinter Sp2000 ([SPRINTER] section, Sprinter tdd-integration §1.1)
	struct
	{
		// 1 = skip the ROM's PLD loader (test default); 0 = full start (user default)
		uint8_t fast_start;
		// 1 = the front-panel turbo allows 21 MHz (MAME "turbo hard")
		uint8_t turbo_allowed;
		// 1 = an INT acknowledge suspends the accelerator until the M1 after RETI (one reading of the
		// PLD's ACC_BLK); 0 = the accelerator also runs in interrupt handlers (default since S6: the
		// literal ACC_BLK preset, MAME, and WAVPLAY's ring refills in its handler; [SPRINTER]
		// AccelIntSuspend=, tdd-accel-sound-input §1.3)
		uint8_t accel_int_suspend = 0;
		// DS12887A NVRAM image ([SPRINTER] CmosFile=); empty = kept for the session only
		char cmos_path[FILENAME_MAX];
		// The two ISA-8 slots ([ISA] section, Sprinter ISA tdd §5): read at instance creation
		sprinterisa::IsaConfig isa;
	} sprinter;

	uint8_t use_comp_pal;
	unsigned pal, num_pals;      // selected palette and total number of pals
	unsigned minres;             // min. screen x-resolution
	unsigned scanbright;         // scanlines intensity

	struct
	{
		uint8_t mix_frames;
		uint8_t mode; // RSM_MODE
	} rsm;

    /// [SLOTS] (ZX-bus slots, architecture.md §6): the cards of the machine; SlotManager plans it at creation. Empty
    /// without the section: the legacy card keys ([SOUND] TurboSound, GSType, MoonSound, CovoxFB, SD, [NETWORK] Card)
    /// are translated into slots then
    SlotConfig slotConfig;

    std::string romSetName;
    std::string romSet128Path;
    std::string romSetSOSPath;
    std::string romSetDOSPath;
    std::string romSetSYSPath;

	char sos_rom_path[FILENAME_MAX];
	char dos_rom_path[FILENAME_MAX];
    char sys_rom_path[FILENAME_MAX];
    char zx48_rom_path[FILENAME_MAX];
	char zx128_rom_path[FILENAME_MAX];
    char plus3_rom_path[FILENAME_MAX];
    char plus2_rom_path[FILENAME_MAX];
    char plus2a_rom_path[FILENAME_MAX];
	char pent_rom_path[FILENAME_MAX];
	char atm1_rom_path[FILENAME_MAX];
	char atm2_rom_path[FILENAME_MAX];
	char atm3_rom_path[FILENAME_MAX];
	char scorp_rom_path[FILENAME_MAX];
	char prof_rom_path[FILENAME_MAX];
	char gmx_rom_path[FILENAME_MAX];
	char profi_rom_path[FILENAME_MAX];
	char profi3_rom_path[FILENAME_MAX];   // [ROM] PROFI3: the Profi v3 system ROM
	char p2666_rom_path[FILENAME_MAX];    // [ROM] P2666: Gluk, TR-DOS, BASIC 128, BASIC 48, FATALL, logo (6 pages)
	char p2666_cmos_path[FILENAME_MAX];   // [P2666] CmosFile: the 64 CMOS cells the MCU keeps (empty: this session only)
	bool p2666_betadisk_wd1793;           // [P2666] BetaDisk=wd1793: the WD1793 on drives A..D instead of the RAM disk
	uint8_t profi_sync_prom;              // [PROFI] SyncProm: a ProfiSyncProm (ports/models/profiboard.h), 0 = the board's own
	uint8_t profi_wait_phase;             // [PROFI] WaitPhase: v5 power-on phase 0..3 of the video WAIT (1 = none)
	uint8_t profi_wait_pentagon;          // [PROFI] WaitConfig=pentagon: v5 jumper SB8, no video WAIT at 3.5 MHz
	uint8_t profi_rom_wait;               // [PROFI] RomWait: v5 ROM one-shot gives 1 wait at 3.5 MHz too
	uint8_t profi_turbo;                  // [PROFI] Turbo: the front-panel turbo switch at power-on
	uint8_t profi_zq3_mhz;                // [PROFI] ZQ3MHz: the v5's third crystal (hi-res CPU clock = ZQ3 / 4), 16-24
	uint8_t profi_ay_clock_new;           // [PROFI] AyClock=new: v5 jumper SB7 "CLCAY NEW", the AY at 1.75 MHz in hi-res too
	uint8_t profi_cpm;                    // [PROFI] CpmSwitch: the v5 front-panel CP/M switch at power-on
	uint8_t profi_dffd_decode;            // [PROFI] DffdDecode: 0 emulators (A15=1, A13=0, A1=0), 1 v50 (A13=0, A1=0),
	                                      // 2 v506 (high byte #DF, A1=0, not from OUT (n),A)
	uint8_t profi_ext_ports;              // [PROFI] ExtPorts: 0 cpm (the extended port map with CP/M and ROM14, the 5.0
	                                      // decoder PROM), 1 sys (also with the DOS latch on and ROM14 = 0, as Karabas Pro),
	                                      // 2 v003 (Djoni's V0.03 PROM, the Profi+: the SYS ROM state, and the long ports
	                                      // beside the VG93 at #1F.. while TR-DOS runs with ROM14 = 1)
	uint8_t profi_karabas;                // [PROFI] Clone=karabas: the Karabas-Pro FPGA clone's clocks and waits (ProfiKarabas)
	uint8_t profi_keyboard;               // [PROFI] Keyboard: a ProfiKeyboard (ports/models/profiboard.h), 0 = the board's own
	char profi_xt_rom_path[FILENAME_MAX]; // [ROM] PROFIXT: the PROFI-XT controller firmware instead of rom/profixt/profi-xt-v1.27.rom
	char kay_rom_path[FILENAME_MAX];
	char quorum_rom_path[FILENAME_MAX];
	char tsl_rom_path[FILENAME_MAX];
	char lsy_rom_path[FILENAME_MAX];
	char phoenix_rom_path[FILENAME_MAX];
	char sprinter_rom_path[FILENAME_MAX];
	char next_rom_path[FILENAME_MAX];
	char next_sd_path[FILENAME_MAX];       // [NEXT] SdCard: a folder (presented as a FAT16 card) or a raw image for card 0; empty = no card
	char next_boot_rom_path[FILENAME_MAX];  // the 8K boot ROM (cores/zxnext bootrom.vhd); empty = the bare personality
	uint8_t next_layer_capture;             // [NEXT] LayerCapture = on|off: the screen records the layers of every frame (design-layer-capture.md); default on
	uint8_t next_zxnddma;                   // [NEXT] ZxnDdma = on|off: the DMA has the zxnDDMA blitter commands (core 3.03.00); default off
	uint8_t next_board_issue;               // [NEXT] Board = issue2|issue4|issue5 (ks1|ks2|ks3): NR #0F, NextBoardIssue; default issue4 (KS2)

#ifdef MOD_GSZ80
	char gs_rom_path[FILENAME_MAX];

	// NeoGS card ([NGS] section, neogs-tdd.md §6)
	NeoGSConfig ngs;
#endif


#ifdef MOD_MONITOR
	char sos_labels_path[FILENAME_MAX];
#endif

	char atariset[64]; // preset for atari
	char keymap_name[64]; // name of ZX keys map
	char keyset[64]; // short name of keyboard layout
	char appendboot[FILENAME_MAX];
	char workdir[FILENAME_MAX];
	uint8_t profi_monochrome;   // [ULA] ProfiMonochrome: a v5 board without palette chips (v3 is always monochrome)

	/*
	struct
	{
		char exec[VS_MAX_FFPATH];  // ffmpeg path/name
		char parm[VS_MAX_FFPARM];  // enc. parameters for ffmpeg
		char vout[VS_MAX_FFVOUT];  // output video file name
		uint8_t newcons;                // open new console for ffmpeg
	} ffmpeg;
	*/
};

struct TEMP
{
	unsigned rflags;    // render_func flags
	unsigned border_add, border_and;   // for scorpion 4T border update
	uint8_t *base, *base_2;  // pointers to Spectrum screen memory
	uint8_t rom_mask, ram_mask;
	uint8_t hi15; // 0 - 16bit color, 1 - 15bit color, 2 - YUY2 colorspace
	unsigned snd_frame_samples;  // samples / frame
	unsigned snd_frame_ticks;    // sound ticks / frame
	unsigned cpu_t_at_frame_start;

	unsigned gx, gy, gdx, gdy; // updating rectangle (used by GDI renderer)
	//RECT client;               // updating rectangle (used by DD_blt renderer)
	bool Minimized;            // window is minimized
	//HDC gdidc;
	unsigned ox, oy, obpp, ofq; // destination video format
	unsigned scx, scy; // multicolor area (320x240 or 384x300), used in MCR renderer
	unsigned odx, ody; // offset to border in surface, used only in flip()
	unsigned rsx, rsy; // screen resolution
	unsigned b_top, b_left, b_right, b_bottom; // border frame used to setup MCR
	unsigned scale; // window scale (x1, x2, x3, x4)
	unsigned mon_scale; // window scale in monitor mode(debugger)

	uint8_t fm_tmp;			// temporary reg for FMAPS writes

	unsigned ataricolors[0x100];
	unsigned shift_mask; // for 16/32 bit modes masks low bits of color components

	struct
	{
		// led coords
		uint32_t *ay;
		uint32_t *perf;
		uint32_t *load;
		uint32_t *input;
		uint32_t *time;
		uint32_t *osw;
		uint32_t *memband;
		uint32_t *fdd;

		int64_t tape_started;
	} led;

	uint8_t profrom_mask;         // Scorpion ProfROM: GAL state-machine bits by image size (64K=0, 128K=1, 256K+=3)
	uint8_t profrom_window_mask;  // Scorpion ProfROM: #7EFD[5:4] select bits by image size (<=256K=0, 512K=1, 1M/2M=3)
	uint8_t comp_pal_changed;

	uint8_t vidblock, sndblock, inputblock, frameskip;
	bool Gdiplus;
	unsigned gsdmaaddr;
	uint8_t gsdmaon;
	uint8_t gs_ram_mask;

	uint8_t offset_vscroll;
	uint8_t offset_vscroll_prev;
	uint8_t offset_hscroll;
	uint8_t offset_hscroll_prev;

	char RomDir[FILENAME_MAX];
	char SnapDir[FILENAME_MAX];
	char HddDir[FILENAME_MAX];
};

#ifndef _WIN32
typedef struct tagRECT
{
	uint16_t left;
	uint16_t top;
	uint16_t right;
	uint16_t bottom;
} RECT;
#endif

struct HOST
{
    char cpu_model[64];          // CPU model unique name

	// Host CPU features
	uint8_t mmx, sse, sse2;
	uint64_t cpufq;		     // x86 t-states per second
	unsigned ticks_frame;	 // x86 t-states in frame
};

extern unsigned sb_start_frame;

enum AY_SCHEME
{
	AY_SCHEME_NONE = 0,
	AY_SCHEME_SINGLE,
	AY_SCHEME_PSEUDO,
	AY_SCHEME_QUADRO,
	AY_SCHEME_POS,
	AY_SCHEME_CHRV,
	AY_SCHEME_AYX32,
	AY_SCHEME_MAX
};

/*
#include "io/wd93/wd93.h"
#include "input.h"
#include "io/zf232/zf232.h"

#if defined(MOD_GSZ80) || defined(MOD_GSBASS)
#include "sound\bass.h"
#include "sound\snd_bass.h"
#endif

#ifdef MOD_GSBASS
#include "sound\gs\gshlbass.h"
#include "sound\gs\gshle.h"
#endif
*/

#define EFF7_4BPP       0x01
#define EFF7_512        0x02
#define EFF7_LOCKMEM    0x04
#define EFF7_ROCACHE    0x08
#define EFF7_GIGASCREEN 0x10	// It is also Turbo bit0 at ATM3 (tsl)
#define EFF7_HWMC       0x20
#define EFF7_384        0x40
#define EFF7_CMOS       0x80

#define aFE_16          0x00
#define aFE_MC          0x01

#define FF77_16         0x00
#define FF77_MC         0x02
#define FF77_ZX         0x03
#define FF77_TX         0x06
#define FF77_TL         0x07
// ATM3 (ZX-Evo BaseConf) video decode is hierarchical: FF77 bits 2..0 select
// the mode family, and only FF77 = 3 consults the EFF7 z-bits (z0 = EFF7.0
// -> 16-color 256x192, z5 = EFF7.5 -> hardware multicolor). See
// Screen::DetectModeATM3 and the BaseConf FPGA video_modedecode.v

// ���� ����� 00 ��� �������
static const uint8_t Q_F_RAM = 0x01;
static const uint8_t Q_RAM_8 = 0x08;
static const uint8_t Q_B_ROM = 0x20;
static const uint8_t Q_BLK_WR = 0x40;
static const uint8_t Q_TR_DOS = 0x80;

enum SNAP
{
	snNOFILE, snUNKNOWN, snTOOLARGE,
	snSP, snZ80, snSNA_48, snSNA_128, snSPG,
	snTAP, snTZX, snCSW,
	snHOB, snSCL, snTRD, snFDI, snTD0, snUDI, snISD, snPRO
};

struct EmulatorState
{
    /// region <Counters>

    uint64_t t_states;      // Cumulative T-State counter. Updated after each frame!!! Used for peripheral synchronization
    uint64_t frame_counter; // Counting each video frame displayed
    uint64_t cpu_t_states = 0;  // CPU T-states of the closed frames, each at its scaled length (turbo counts more):
                                // a clock that survives a speed change (Core::AdjustFrameCounters adds each frame).
                                // Not machine state: not in snapshots, TTD checkpoints or the state hash

    /// endregion </Counters>

    /// region <Frame cost accounting (WebAPI GET /frame_cost)>

    // Work-vs-idle accounting. tstates_halted_current is incremented from the
    // halted branch of Z80::Z80Step on the emulation thread; the rollup runs in
    // Core::AdjustFrameCounters at the frame boundary. Readers (WebAPI) get
    // approximate values without locks — totals are monotonic and the
    // per-frame fields are advisory.
    uint32_t tstates_halted_current = 0;  // Halted t-states accumulated in the in-flight frame
    uint32_t tstates_halted_last = 0;     // Halted t-states in the last completed frame
    uint64_t tstates_halted_total = 0;    // Cumulative halted (idle) t-states
    uint64_t tstates_frame_total = 0;     // Cumulative frame t-states (active + halted)
    uint64_t frame_cost_frames = 0;       // Completed frames accounted

    /// endregion </Frame cost accounting>

    /// region <Screen digest change tracking (WebAPI GET /state/screen/digest)>

    // Poll-driven change detection: updated by the digest endpoint on every
    // read. changed == (combined digest differs from last_screen_digest).
    uint64_t last_screen_digest = 0;       // Combined digest returned by the previous poll
    uint64_t last_screen_digest_frame = 0; // Frame counter at that poll

    /// endregion </Screen digest change tracking>

    /// region <Runtime CPU parameters>

    // Example:
    // base_z80_frequency = 3'500'000;          - Base Z80 frequency is 3.5MHz
    // current_z80_frequency = 14'000'000;      - Current Z80 frequency is 14Mhz
    // current_z80_frequency_multiplier = 4;    - Current frequency multiplier is x4
    uint32_t base_z80_frequency;                // x1 base CPU clock generator (in Hz)
    uint32_t current_z80_frequency;             // xN CPU clock generator (in Hz)
    uint8_t current_z80_frequency_multiplier;   // Frequency multiplier comparing to CPU base
    uint8_t next_z80_frequency_multiplier;      // Queued multiplier to apply at next frame start (prevents mid-frame changes)
    uint8_t hw_turbo_ratio;                     // Model-neutral HARDWARE turbo: the guest-visible CPU clock multiplier,
                                                // 1..8 (1 = base clock, 2 = e.g. Scorpion / ATM 7 MHz, 4 = 14 MHz clones,
                                                // 6 = Sprinter 21 MHz). Maintained by the model's port decoder from its
                                                // own latch (Scorpion: scorpion.turbo; ATM: its turbo bits). The Z80
                                                // multiplies it with the host speed control; audio/video descale it

    uint8_t hw_turbo_ratio_applied;             // hw_turbo_ratio as composed into current_z80_frequency_multiplier at
                                                // the last frame boundary (or by Z80::ApplyHardwareTurboNow). The
                                                // decoder may change hw_turbo_ratio mid-frame; the frame that is
                                                // executing still runs with the APPLIED value, so the audio helpers
                                                // below must use this one (a mid-frame flip otherwise made
                                                // HostSpeedMultiplier() read 0 for that frame - "blip delivered 958,
                                                // accumulator expects 882"). Never 0: 1 is the base clock
    uint8_t hw_clock_den;                       // Denominator of the hardware clock ratio: CPU T per base T =
                                                // hw_turbo_ratio / hw_clock_den. 1 (or 0) for every machine with a
                                                // clock that is a whole multiple of 3.5 MHz; the Profi in hi-res runs
                                                // at 3 / 5 MHz = 6/7, 10/7 (design-hires.md section 2). Requested by the
                                                // decoder together with hw_turbo_ratio
    uint8_t hw_clock_den_applied;               // hw_clock_den as composed into the running clock (see the _applied
                                                // ratio above). Read through ClockDen()
    uint8_t hw_contention_disabled;             // A board that switches the video memory contention off at run time (the Next
                                                // above 3.5 MHz, NR #08 bit 6): 1 = off whatever the video mode says
    uint8_t ula_sixty_hz;                       // The Next's 60 Hz frame (NR #05 bit 2 as latched at the frame sync, never with the
                                                // Pentagon): the 264-line raster of the family in ula_timing_class
    uint8_t ula_timing_class;                   // A board that switches its frame timing at run time says which family
                                                // the video logic follows: 0 = the model's own, 1 = 48K, 2 = 128K / +2,
                                                // 3 = +2A / +3 (the frame of the 128K), 4 = Pentagon. Read by the
                                                // per-frame video mode detection

    /// Denominator of the clock in effect; 1 for every machine at a whole multiple of the base clock
    uint32_t ClockDen() const { return hw_clock_den_applied > 1 ? hw_clock_den_applied : 1u; }

    /// CPU T-states of `baseT` base (3.5 MHz) T-states at the composed clock: the frame length and the INT window
    /// the CPU loop runs against. Host speed x hardware ratio / denominator
    uint32_t BaseToCpuT(uint32_t baseT) const
    {
        const uint32_t multiplier = current_z80_frequency_multiplier ? current_z80_frequency_multiplier : 1u;
        if (hw_clock_den_applied <= 1) [[likely]]
            return baseT * multiplier;
        return static_cast<uint32_t>(static_cast<uint64_t>(baseT) * multiplier / hw_clock_den_applied);
    }
    /// The same, read by a tool from another thread while the machine runs (LiveRead: a frame start may apply a queued
    /// clock change under the reader, which then sees the old or the new clock)
    uint32_t BaseToCpuTLive(uint32_t baseT) const
    {
        const uint8_t live = LiveRead(current_z80_frequency_multiplier);
        const uint32_t multiplier = live ? live : 1u;
        const uint8_t den = LiveRead(hw_clock_den_applied);
        if (den <= 1)
            return baseT * multiplier;
        return static_cast<uint32_t>(static_cast<uint64_t>(baseT) * multiplier / den);
    }

    /// Base (raster) T-state of the in-frame CPU position `t`: what the ULA / video and the frame counters see
    uint32_t CpuToBaseT(uint32_t t) const
    {
        const uint32_t multiplier = current_z80_frequency_multiplier ? current_z80_frequency_multiplier : 1u;
        if (hw_clock_den_applied <= 1) [[likely]]
        {
            // asked after every instruction: a shift for the usual 1, 2, 4, 8, 16 (a division is dear on x86)
            if ((multiplier & (multiplier - 1)) == 0)
                return t >> std::countr_zero(multiplier);
            return t / multiplier;
        }
        return static_cast<uint32_t>(static_cast<uint64_t>(t) * hw_clock_den_applied / multiplier);
    }

    /// Host speed-control multiplier alone (current = host x hw_turbo_ratio_applied).
    /// Audio sample budgeting must use THIS: the host control makes frames
    /// run faster in wall-clock (excess audio is dropped knowingly), whereas
    /// the Scorpion hardware turbo keeps the 20 ms frame and only multiplies the
    /// CPU T-states inside it - the AY/beeper/Covox clocks are unchanged
    /// (hardware-reference 13, profrom-nmi-gaps-and-findings.md 8.5)
    uint8_t HostSpeedMultiplier() const
    {
        if (hw_turbo_ratio_applied <= 1) [[likely]]
            return current_z80_frequency_multiplier;
        return static_cast<uint8_t>(current_z80_frequency_multiplier / hw_turbo_ratio_applied);
    }
    /// The same, read by a tool from another thread while the machine runs (LiveRead: the frame start may change
    /// it under the reader, which then sees the old or the new multiplier)
    uint8_t HostSpeedMultiplierLive() const
    {
        const uint8_t multiplier = LiveRead(current_z80_frequency_multiplier);
        const uint8_t ratio = LiveRead(hw_turbo_ratio_applied);
        return ratio <= 1 ? multiplier : static_cast<uint8_t>(multiplier / ratio);
    }

    /// Descale a CPU T-state position into the audio time base: under a
    /// hardware turbo the CPU counts N x T-states per real-time frame, so the
    /// sound renderers (blip_buf at CPU_CLOCK_RATE, AY PLL) see t/N - the same
    /// descale Screen::GetCurrentTstate applies for the ULA
    uint32_t AudioTstate(uint32_t t) const
    {
        if (hw_turbo_ratio_applied <= 1 && hw_clock_den_applied <= 1) [[likely]]
            return t;
        const uint32_t ratio = hw_turbo_ratio_applied ? hw_turbo_ratio_applied : 1u;
        if (hw_clock_den_applied <= 1)
            return t / ratio;
        return static_cast<uint32_t>(static_cast<uint64_t>(t) * hw_clock_den_applied / ratio);
    }

    /// TTD time units per base (1x) T-state: the least common multiple of the
    /// model's hardware CPU clock ratios (1 = no turbo; Scorpion and ATM 7.10
    /// 2; ZX-Evo 4; a 1x / 6x machine such as the Sprinter 6; ZX Next 8). One unit is the
    /// shortest T-state the model can run at. Set once from the model's port
    /// decoder (TtdClockUnits). With a fractional ratio (hw_clock_den) the
    /// numerators count: the Profi v5 in hi-res at 10/7 and 20/7 needs 20, so a
    /// CPU T-state is 7 units at 10/7 (units x den / ratio stays whole)
    uint8_t ttd_clock_units;

    /// TTD time units per CPU T-state at the applied clock. The in-frame
    /// counter z80.t counts CPU T-states at the current clock and is rescaled
    /// when a hardware turbo switches mid-frame, so the same value can name two
    /// instants of one frame; t x this factor names the instant uniquely and
    /// grows monotonically through every switch (B4)
    uint32_t TtdUnitsPerTState() const
    {
        return TtdUnitsPerTState(ttd_clock_units, hw_turbo_ratio_applied, hw_clock_den_applied);
    }
    /// The same from the three fields as given (a reader on another thread passes them read live)
    static uint32_t TtdUnitsPerTState(uint8_t clockUnits, uint8_t ratioApplied, uint8_t denApplied)
    {
        // Hot path (every journaled write): units is a multiple of every ratio
        // the model selects, so the division is exact. Machines at the base
        // clock (every machine without a turbo) never divide
        const uint32_t units = clockUnits ? clockUnits : 1;
        if (ratioApplied <= 1 && denApplied <= 1) [[likely]]
            return units;
        const uint32_t ratio = ratioApplied ? ratioApplied : 1u;
        const uint32_t perT = units * (denApplied > 1 ? denApplied : 1u) / ratio;
        return perT ? perT : 1;
    }

    /// In-frame CPU position `t` (z80.t) in TTD time units
    uint32_t TtdTInFrame(uint32_t t) const { return t * TtdUnitsPerTState(); }

    /// endregion </Runtime CPU parameters


    /// region <Port state>
	uint8_t p7FFD, pFE, pEFF7;          // Common ports
	uint8_t pBFFD, pFFFD;               // AY sound-specific
	uint8_t pDFFD, pFDFD, p1FFD, pFF77; // Models with extended memory-specific
	/// endregion </Port state>

	/// region <Access flags>
	bool video_memory_changed;  // [Debug mode only] Indicates if video memory was changed
	/// endregion </Access flags>

	// A board NMI waits for the frame INT: read by Z80::ProcessInterrupts on every model,
	// set only by the ZX-Evo board NMI (EvoState::inNmi / nmiEntry)
	bool nmiAtIntStartPending = false;

	uint8_t wd_shadow[4]; // 2F, 4F, 6F, 8F

	unsigned active_ay;

	uint8_t flags = 0x00; // Stores execution flags
	uint8_t border_attr;

	struct
	{
		uint64_t edge_change;
		uint8_t *play_pointer; // or NULL if tape stopped
		uint8_t *end_of_tape;  // where to stop tape
		unsigned index;    // current tape block
		unsigned tape_bit;
		//      SNDRENDER sound; //Alone Coder
	} tape;
	
	uint8_t comp_pal[0x10];
	uint8_t ulaplus_cram[64];
	uint8_t ulaplus_mode;
	uint8_t ulaplus_reg;

	/// region <Hardware-family state>
	// Model-specific latches and RAM, one plain struct per hardware family (no pointers: reset is
	// EmulatorState{}, TTD copies field by field). docs/inprogress/2026-10-07-model-state/tdd.md
	AtmState atm;             // ATM Turbo 1 / 2+ / 3, ZX-Evo BaseConf (shared by the three ATM decoders)
	EvoState evo;             // ATM3 / ZX-Evo BaseConf decoder only
	ScorpionState scorpion;   // Scorpion ZS-256 (Turbo+, ProfROM, SMUC)
	GmxState gmx;             // Scorpion GMX card register file (#00, #78FD, scroller, Magic latch)
	ProfiState profi;         // Profi (front-panel switches, hi-res palette)
	P2666State p2666;         // Pentagon 2.666 LE (#xx77, dispatcher windows, DOS latch, palette words, INT pulse)
	/// endregion </Hardware-family state>
};

static_assert(std::is_trivially_copyable_v<EmulatorState>,
              "EmulatorState is reset by assignment and copied by TTD: no owning members");

// bits for State::flags
#define CF_DOSPORTS     0x01    // tr-dos ports are accessible
#define CF_TRDOS        0x02    // DOSEN trigger
#define CF_SETDOSROM    0x04    // tr-dos ROM become active at #3Dxx
#define CF_LEAVEDOSRAM  0x08    // DOS ROM will be closed at executing RAM
#define CF_LEAVEDOSADR  0x10    // DOS ROM will be closed at pc>#4000
#define CF_CACHEON      0x20    // cache active
#define CF_Z80FBUS      0x40    // unstable data bus
#define CF_PROFROM      0x80    // PROF-ROM active

struct virtkeyt
{
	const char *name;
	uint16_t di_key, virtkey;
};

struct keyports
{
	volatile uint8_t *port1, *port2;
	uint8_t mask1, mask2;
};

struct zxkey
{
	const char *name;
	volatile uint8_t * /*const*/ port; //Alone Coder
	/*const*/ uint8_t mask; //Alone Coder
};

struct zxkeymap1
{
	const char *name;
	zxkey *zxk;
	unsigned zxk_size;
};

struct action
{
	const char *name;
	void(*func)();
	uint16_t k1, k2, k3, k4;
};

// flags for video filters
								// misc options
#define RF_BORDER   0x00000002   // no multicolor painter, MemoryRead directly from spectrum memory
#define RF_MON      0x00000004   // not-flippable surface, show mouse cursor
#define RF_DRIVER   0x00000008   // use options from driver
//#define RF_VSYNC    0x00000010   // force VSYNC
#define RF_D3D      0x00000010   // use d3d for windowed mode
#define RF_GDI      0x00000020   // output to window
#define RF_CLIP     0x00000040   // use DirectDraw clipper for windowed mode
#define RF_OVR      0x00000080   // output to overlay

								 // main area size
#define RF_1X       0x00000000   // 256x192,320x240 with border (default)
#define RF_2X       0x00000100   // default x2
#define RF_3X       0x00000001   // default x3
#define RF_4X       0x00000200   // default x4
#define RF_64x48    0x00000400   // 64x48  (for chunky 4x4)
#define RF_128x96   0x00000800   // 128x96 (for chunky 2x2)

#define RF_8        0x00000000   // 8 bit (default)
#define RF_8BPCH    0x00001000   // 8-bit per color channel. GDI mode => 32-bit surface. 8-bit mode => grayscale palette
#define RF_YUY2     0x00002000   // pixel format: 16bit, YUY2
#define RF_16       0x00004000   // hicolor mode (RGB555/RGB565)
#define RF_32       0x00008000   // true color

#define RF_USEC32   0x00010000  // use c32tab
#define RF_USE32AS16 0x0020000  // c32tab contain hi-color WORDS
#define RF_USEFONT  0x00040000  // use font_tables
#define RF_PALB     0x00080000  // palette for bilinear filter
#define RF_COMPPAL  0x00100000  // use palette from ATM palette registers
#define RF_GRAY     0x00200000  // grayscale palette

#define RF_MONITOR (RF_MON | RF_GDI | RF_2X)
