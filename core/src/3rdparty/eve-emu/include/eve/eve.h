/* eve-emu - FT812 emulator library (and the VDAC4 profile of it). Chip API.
 *
 * Plain C. All functions take the chip first; none of them call back into the host
 * except the decoder interfaces of decoders.h. The library knows nothing about the
 * host machine: the chip has an SPI port, a clock input, an interrupt pin and a
 * picture output. */
#ifndef EVE_EVE_H
#define EVE_EVE_H

#include <stddef.h>
#include <stdint.h>

#include "eve/decoders.h"
#include "eve/version.h"

#ifdef __cplusplus
extern "C" {
#endif

/* --- Lifetime and configuration ---------------------------------------------------- */

typedef struct EveChip EveChip;

typedef enum EveModel
{
    EVE_MODEL_FT812 = 0, /* FT812 (the default) */
    EVE_MODEL_VDAC4 = 1  /* VDAC4 board: the FT812 of its Tang Nano 20K core and BL616
                            coprocessor (see "VDAC4 profile" below) */
} EveModel;

typedef struct EveConfig
{
    uint32_t structSize;         /* sizeof(EveConfig), for later extension */
    EveModel model;
    uint32_t externalClockHz;    /* VDAC2: 8 000 000 */
    const uint8_t* romImage;     /* the FT81x ROM 0x1E0000..0x2FFFFF (1152 KB, fonts 16-34).
                                    A shorter image is taken as the end of that range:
                                    (0x300000 - romImageSize) .. 0x2FFFFF. NULL = ROM reads
                                    return 0 */
    size_t romImageSize;         /* the library keeps the pointer; the host keeps the memory */
    const EveDecoders* decoders; /* NULL = built-ins only */
} EveConfig;

typedef struct EveBuildInfo
{
    uint32_t version; /* (major << 16) | (minor << 8) | patch */
    uint8_t builtinInflate, builtinPng, builtinJpeg;
} EveBuildInfo;

void EveGetBuildInfo(EveBuildInfo* out);
EveChip* EveCreate(const EveConfig* config); /* NULL if a required decoder is missing */
void EveDestroy(EveChip* chip);
void EveReset(EveChip* chip);                /* power-on (VDAC4: the FT core power-up, below) */
/* Reason of the last failed EveCreate / EveLoadState on the calling thread
   (thread-local; "" when there was none). */
const char* EveLastError(void);

/* --- Host bus ---------------------------------------------------------------------- */

void EveSelect(EveChip* chip, int selected); /* CS_N low (1) / high (0) */
uint8_t EveExchange(EveChip* chip, uint8_t mosi);
/* `count` 32-bit words (little-endian bytes) at address, address + 4, ... (22-bit addresses) as
   that many write transactions of one word each would store them, while the words lie in RAM_G:
   the number written; it stops at the first word that does not (the caller sends that one as a
   transaction). 0 while CS_N is low, the chip is not ACTIVE or a VDAC4 reset sweep runs. */
size_t EveWriteRamGWords(EveChip* chip, uint32_t address, const uint8_t* words, size_t count);

/* --- Time -------------------------------------------------------------------------- */

void EveAdvance(EveChip* chip, uint64_t systemClocks);
/* Clocks until the next INT_N change, frame end, coprocessor completion or timer;
   UINT64_MAX when nothing is scheduled. */
uint64_t EveClocksToNextEvent(const EveChip* chip);
uint32_t EveSystemClockHz(const EveChip* chip); /* 0 while stopped */
uint64_t EveTotalClocks(const EveChip* chip);   /* since creation; not REG_CLOCK */

/* How long coprocessor work takes. INSTANT (the default): every command completes as soon
   as it is in the ring. FIRMWARE: each step takes the system clocks the FT81x firmware
   spends on it (one firmware instruction per clock), and REG_CMD_READ, REG_CMDB_SPACE and
   INT_CMDEMPTY move when it is done. In both, a memory command longer than the whole address space (a garbage
   size: CMD_MEMSET, MEMZERO, MEMCPY, APPEND, MEMCRC up to 4 GB) runs at the firmware's clocks per byte, in pieces,
   until it ends or REG_CPURESET stops it, as on the chip (instant timing still moves REG_CMD_READ at its start).
   Host configuration, not saved with the state. */
typedef enum EveCoprocessorTiming
{
    EVE_COPRO_TIMING_INSTANT = 0,
    EVE_COPRO_TIMING_FIRMWARE = 1
} EveCoprocessorTiming;
void EveSetCoprocessorTiming(EveChip* chip, EveCoprocessorTiming timing);

/* --- Touch ------------------------------------------------------------------------- */

/* The resistive touch panel, an ideal one: pressed at pixel (x, y) of the screen as wired,
   with pressure (REG_TOUCH_RZ, 0 = the firmest; a touch above REG_TOUCH_RZTHRESH reads as
   none), or released. REG_TOUCH_RAW_XY reads the pixel, REG_TOUCH_SCREEN_XY the pixel
   through REG_TOUCH_TRANSFORM_A ... F. REG_TOUCH_TAG_XY and REG_TOUCH_TAG follow when the
   scan draws the line of that point (not while EveSetOutput's drawing is 0). REG_TOUCH_MODE
   decides when the panel is read: 3 (continuous, the default) at each call and each frame,
   2 at each frame, 1 when the host writes 1 to it, 0 never. A press raises INT_TOUCH,
   each reading INT_CONVCOMPLETE, a new REG_TOUCH_TAG INT_TAG. The touch registers keep what
   the host writes to them until the first call. CMD_CALIBRATE takes its taps from the panel
   (hold each 4 frames or more). Saved with the state. */
void EveSetTouch(EveChip* chip, int32_t x, int32_t y, uint32_t pressure);
void EveReleaseTouch(EveChip* chip);

/* --- Pins and backlight -------------------------------------------------------------- */

/* The chip's pins as a board sees them, in REG_GPIOX's layout: GPIO0 ... GPIO3 in bits 0-3,
   DISP in bit 15 (REG_GPIO's bits 0, 1 and 7 are GPIO0, GPIO1 and DISP: writing either
   register sets both). A pin is an output when its REG_GPIOX_DIR bit is 1: its level is the
   one written; an input reads the board's level (EveSetPinInputs). The backlight is
   REG_PWM_DUTY (0: off ... 128: full) at REG_PWM_HZ (250 ... 10000), as written. changes
   counts the writes that changed a direction, an output level or the backlight: a host
   polls it to redraw its LED or panel only when needed. */
#define EVE_PIN_GPIO0 0x0001u
#define EVE_PIN_GPIO1 0x0002u
#define EVE_PIN_GPIO2 0x0004u
#define EVE_PIN_GPIO3 0x0008u
#define EVE_PIN_DISP 0x8000u
typedef struct EvePins
{
    uint32_t direction;     /* EVE_PIN_* bits: 1 = output */
    uint32_t level;         /* EVE_PIN_* bits: 1 = high */
    uint32_t backlightDuty; /* REG_PWM_DUTY */
    uint32_t backlightHz;   /* REG_PWM_HZ */
    uint64_t changes;
} EvePins;
void EveGetPins(const EveChip* chip, EvePins* out);
/* The board's levels (EVE_PIN_* bits) on the pins that are inputs; 0 until set. Host
   configuration, not saved with the state, kept across EveReset. */
void EveSetPinInputs(EveChip* chip, uint32_t levels);

/* --- Outputs ----------------------------------------------------------------------- */

int EveIntAsserted(const EveChip* chip); /* INT_N low */

typedef struct EveTiming
{
    uint16_t hcycle, hoffset, hsize, hsync0, hsync1;
    uint16_t vcycle, voffset, vsize, vsync0, vsync1;
    uint16_t pclkDivider;
    uint32_t pixelClockHz;
    uint64_t framePeriodClocks;
} EveTiming;
void EveGetTiming(const EveChip* chip, EveTiming* out);

/* The host owns the frame buffer (ARGB8888). drawing = 0 keeps all timing and draws
   nothing. A mode larger than the capacity is clipped. */
void EveSetOutput(EveChip* chip, uint32_t* framebuffer, uint32_t stridePixels,
                  uint32_t widthCapacity, uint32_t heightCapacity, int drawing);
/* As EveSetOutput, but the lines the chip owes are not caught up first: the next catch-up draws (or passes)
   them with this output. For a host that has just loaded a state (EveLoadState, EveMemoryRestored): the lines
   owed are the loaded frame's, which belong to the output of that state, not to the one it replaces. */
void EveSetOutputAfterLoad(EveChip* chip, uint32_t* framebuffer, uint32_t stridePixels,
                           uint32_t widthCapacity, uint32_t heightCapacity, int drawing);
uint64_t EveCompletedFrames(const EveChip* chip); /* frames fully scanned out */

/* Display list swaps as they happen, for a host that logs which list each scan shows. EVE_SWAP_REQUESTED:
   REG_DLSWAP written with DLSWAP_LINE (1) or DLSWAP_FRAME (2) (a write of 0 or 3 asks for nothing); EVE_SWAP_APPLIED:
   the pending list became the shown one, at the end of a line (DLSWAP_LINE), at the frame event (DLSWAP_FRAME) or at
   once when no picture is being scanned (`unscanned`: the request then, or a timing change that stopped the scan).
   A frame scanned with no swap tells nothing (EveCompletedFrames counts it).
   Called on the thread that advances the chip (the SPI and EveAdvance calls), never on the renderer, in the order
   the events happen; with no observer nothing is made. The callback may read the chip (EveGetDisplayList, EvePeek,
   the registers) but must neither write it nor move its time. Host configuration, not saved with the state, kept
   across EveReset; onSwap NULL turns it off. */
#define EVE_SWAP_REQUESTED 0u
#define EVE_SWAP_APPLIED 1u
#define EVE_SWAP_FROM_HOST 0u        /* a host write of REG_DLSWAP */
#define EVE_SWAP_FROM_COPROCESSOR 1u /* CMD_SWAP, or a command that swaps itself (CMD_LOGO, CMD_CALIBRATE, ...) */
#define EVE_SWAP_FROM_STATE 2u       /* applied: a swap that was pending in a state loaded (EveLoadState) */
typedef struct EveSwapEvent
{
    uint8_t kind;      /* EVE_SWAP_REQUESTED, EVE_SWAP_APPLIED */
    uint8_t mode;      /* the request's: 1 = DLSWAP_LINE, 2 = DLSWAP_FRAME */
    uint8_t source;    /* who wrote REG_DLSWAP: EVE_SWAP_FROM_* */
    uint8_t changed;   /* applied: the shown list's words differ from the ones shown before */
    uint8_t unscanned; /* applied at once, with no picture being scanned */
    uint32_t line;     /* the scan line (applied by DLSWAP_LINE: the line at whose end) */
    uint64_t clock;    /* EveTotalClocks at the event. CMD_SWAP's request with firmware timing
                          (EveSetCoprocessorTiming): the clock of its write of REG_DLSWAP in firmware time, which is
                          late in the command and may be ahead of EveTotalClocks at the call */
    uint64_t frame;    /* REG_FRAMES at the event (64 bits; applied by DLSWAP_FRAME: before the frame's increment) */
    uint64_t dlVersion; /* the shown list's version after the event: the same version, the same words */
} EveSwapEvent;
typedef void (*EveSwapCallback)(void* user, const EveSwapEvent* event);
void EveSetSwapObserver(EveChip* chip, EveSwapCallback onSwap, void* user);

/* RAM_G stores as they happen, for a host that looks for writes into what the display lists read: every byte the
   host (SPI, EveWriteRamGWords) or the coprocessor stores into RAM_G, an equal value too, with EveTotalClocks at the
   store. Called on the thread that advances the chip, in order; the callback may read the chip (EveWalkDisplayList,
   EvePeek) but must neither write it nor move its time. A state load or EveMemoryRestored is not a store. Host
   configuration, not saved with the state, kept across EveReset; onWrite NULL turns it off. */
#define EVE_RAMG_WRITE_HOST 0u
#define EVE_RAMG_WRITE_COPROCESSOR 1u
typedef void (*EveRamGWriteCallback)(void* user, uint32_t address, uint8_t source, uint64_t clock);
void EveSetRamGWriteObserver(EveChip* chip, EveRamGWriteCallback onWrite, void* user);

/* Drawing on a thread of its own. On: the chip keeps all its timing, coprocessor and registers on the
   caller's thread and queues what it would draw, with a copy of the inputs of that moment; a renderer thread
   draws it into the frame buffer. The picture, the line costs, the metrics, REG_TAG and the touch's tag (REG_TOUCH_TAG,
   REG_TOUCH_TAG_XY, INT_TAG) are those of the drawing on the caller's thread, whatever the renderer's pace (the producer runs at most two frames ahead).
   onFrame (may be NULL) is called on the renderer thread at each frame end, after the frame's last line is
   drawn and its metrics folded; the frame buffer holds that frame until it returns. `frame`: the frame's
   EveCompletedFrames count (what the chip's own call returns right after that frame). `drawn` = 0: the frame
   was passed without drawing (EveSetOutput drawing = 0). The calls that read the drawing's state
   (EveSaveState, EveGetLineCost, EveGetFrameMetrics, EveProbePixel, a host read of REG_TAG) wait for the
   renderer; EveSetOutput with another buffer or size waits too, so the old buffer is free when it returns.
   They may be called from onFrame without a wait. Off: waits, the drawing's state comes back to the chip.
   0 = done; 1 (EveLastError) if the renderer could not start. Turn it off before EveDestroy when onFrame
   uses the host's objects. */
typedef void (*EveFrameCallback)(void* user, uint64_t frame, int drawn);
int EveSetAsyncDrawing(EveChip* chip, int on, EveFrameCallback onFrame, void* user);
int EveAsyncDrawing(const EveChip* chip);
/* Wait until the renderer has drawn everything queued. The lines drawn on the GPU (EveSetGpuDrawing) go into the
   frame buffer, those of the frame in flight too (a host that shows a frame stopped inside it); otherwise, with the
   renderer off, a no-op */
void EveDrawingBarrier(EveChip* chip);
/* Wait until the renderer has finished every frame queued (onFrame called for each; off: as EveDrawingBarrier):
   the lines of the next frame may still be drawing. REG_TAG reads as after
   EveDrawingBarrier: the renderer keeps the tag of this point, the chip takes it when its
   register is read (a host read, EvePeek, EveGetRegion of "REG") */
void EveFramesBarrier(EveChip* chip);
/* EveFramesBarrier up to a point: wait until the renderer has finished the first `frameEnds` frames queued since
   asynchronous drawing started (EveQueuedFrameEnds at some earlier moment), not the ones queued after. A host that
   runs a frame of its own between the call and its barrier lets the renderer draw that much behind (the frame it
   presents is one host frame late) instead of waiting for it every frame. REG_TAG as after EveFramesBarrier. */
void EveFramesBarrierTo(EveChip* chip, uint64_t frameEnds);
/* Frame ends queued for the renderer since asynchronous drawing started (0 when off) */
uint64_t EveQueuedFrameEnds(const EveChip* chip);

/* Frames left undrawn. A frame the host will not show need not be drawn: its colour pixels never reach the frame
   buffer (which keeps the last frame drawn), while everything else the drawing does happens as it would - the
   bitmap handles, REG_TAG and the touch's tag (their lines are drawn, without putting them out), INT_TAG. Its line
   costs and frame metrics read valid = 0 (as with EveSetOutput drawing = 0); onFrame gets drawn = 0. The frames
   that are drawn are exactly the frames of EVE_DRAW_EVERY_FRAME.
   EVE_DROP_WHEN_BEHIND: with EveSetAsyncDrawing on, a frame starting while the renderer still has two drawn frames
   to finish is not drawn (a host running faster than the renderer draws: turbo, fast forward); a frame that is not
   drawn does not hold the producer back. Without the renderer every frame is drawn.
   EVE_DRAW_REQUESTED: only a frame starting after EveRequestFrame is drawn (one request, one frame), with or
   without the renderer. */
typedef enum EveFrameDrop
{
    EVE_DRAW_EVERY_FRAME = 0,
    EVE_DROP_WHEN_BEHIND = 1,
    EVE_DRAW_REQUESTED = 2
} EveFrameDrop;
void EveSetFrameDrop(EveChip* chip, EveFrameDrop drop);
void EveRequestFrame(EveChip* chip);

/* Sound: the mix of the sound effect (REG_SOUND, REG_PLAY, REG_VOL_SOUND) and the sample
   playback (REG_PLAYBACK_*, REG_VOL_PB) as signed 16-bit mono samples at
   EVE_AUDIO_SAMPLE_RATE, made as time moves. Off until the host gives a capacity in samples
   (0 turns it off again); when the host reads less than comes, the oldest samples are
   dropped. The engine itself always runs: REG_PLAY, REG_PLAYBACK_PLAY,
   REG_PLAYBACK_READPTR and the interrupts follow it with the output on or off. Host
   configuration, not saved with the state. */
#define EVE_AUDIO_SAMPLE_RATE 48000
int EveSetAudioOutput(EveChip* chip, size_t capacitySamples); /* 0 = ok */
size_t EveReadAudio(EveChip* chip, int16_t* samples, size_t maxSamples); /* oldest first */

/* --- State ------------------------------------------------------------------------- */

size_t EveStateSize(const EveChip* chip);          /* fixed for the chip's lifetime */
void EveSaveState(const EveChip* chip, void* out); /* control state + in-flight header */
int EveLoadState(EveChip* chip, const void* in, size_t size); /* 0 = ok */
/* Where the metrics block (EveGetFrameMetrics) sits in the EveSaveState record. It measures the drawing, not the
   chip: lines drawn on the GPU (EveSetGpuDrawing) or left undrawn are not measured, so the same chip state has other
   metrics on another host or at another load. A host that compares states for determinism (a time-travel hash)
   leaves these bytes out */
void EveStateMetricsRange(size_t* offset, size_t* size);

typedef struct EveRegion
{
    const char* name; /* "RAM_G", "DL0", "DL1", "REG", "CMD", "SPECIAL", "SCREENSHOT", "INFLIGHT"; VDAC4: "VDAC4_3D" */
    uint8_t* base;
    size_t size;
    const uint64_t* dirty; /* one bit per 4 KB page */
    size_t pageCount;
} EveRegion;
size_t EveRegionCount(const EveChip* chip);
void EveGetRegion(const EveChip* chip, size_t index, EveRegion* out);
void EveClearDirty(EveChip* chip);
void EveMemoryRestored(EveChip* chip); /* the host wrote region contents back */

/* --- Inspection (never changes state) ---------------------------------------------- */

typedef enum EveCoproPhase
{
    EVE_COPRO_IDLE = 0,         /* ring empty */
    EVE_COPRO_EXECUTING = 1,    /* a command is running, costLeft clocks to its next step */
    EVE_COPRO_WAITING_DATA = 2, /* a command waits for ring or media FIFO data */
    EVE_COPRO_WAITING_SWAP = 3, /* CMD_DLSTART waits for a pending swap */
    EVE_COPRO_FAULT = 4,        /* faulted; REG_CMD_READ = 0xFFF */
    EVE_COPRO_RESET = 5         /* held in reset by REG_CPURESET bit 0 */
} EveCoproPhase;

typedef struct EveCoproView
{
    uint32_t readPtr, writePtr; /* REG_CMD_READ, REG_CMD_WRITE */
    uint32_t cmdDl;             /* REG_CMD_DL */
    EveCoproPhase phase;
    uint32_t command;           /* code of the command in progress, 0 when none */
    uint32_t commandAddress;    /* ring offset of that command */
    uint64_t costLeft;          /* system clocks until its next step */
    uint32_t faultCommand;      /* the command that faulted, 0 when none */
    const char* faultReason;    /* static text, "" when none */
    int32_t matrix[6];          /* current matrix a..f, 16.16 */
    uint32_t fontPointers[32];  /* font metric block per handle */
    uint32_t scratchHandle, numberBase;
    uint32_t mediaFifoBase, mediaFifoSize;
    uint32_t bgColor, fgColor, gradColor;
} EveCoproView;

typedef struct EveLineCost
{
    uint32_t line;        /* visible line, 0 = first */
    uint32_t valid;       /* 0: the line has not been drawn since the last state change */
    uint32_t commands;    /* display list commands executed (subroutines counted per call) */
    uint32_t fillClocks;  /* clocks of pixel filling */
    uint32_t totalClocks; /* commands + fillClocks */
    uint32_t budget;      /* clocks available for the line */
    uint32_t overflow;    /* 1 when totalClocks > budget */
} EveLineCost;

/* Line budget metrics of the last completed frame (line-budget-metrics design): replaced at
 * every frame end (REG_FRAMES increment), part of the saved chip state (EveSaveState). */
typedef struct EveFrameMetrics
{
    uint64_t frame;         /* REG_FRAMES value of the frame described */
    uint32_t valid;         /* 1: every visible line was drawn and measured; 0: not drawn */
    uint32_t lines;         /* visible lines (VSIZE) */
    uint32_t hardBudget;    /* clocks a line has (HCYCLE x PCLK, spec 5.2) */
    uint32_t softBudget;    /* the warning threshold used for this frame */
    uint32_t worstLine;     /* the most expensive line */
    uint32_t worstClocks;   /* and its cost */
    uint64_t totalClocks;   /* sum over the lines */
    uint32_t linesOverSoft; /* softBudget < cost <= hardBudget */
    uint32_t linesOverHard; /* cost > hardBudget */
} EveFrameMetrics;

typedef struct EvePixelSource
{
    uint32_t color;         /* final output ARGB8888 */
    uint32_t written;       /* 0: no primitive touched the pixel */
    uint32_t commandIndex;  /* display list index of the vertex that last wrote it */
    uint32_t command;       /* the display list word at that index */
    uint8_t primitive;      /* BEGIN value, 0 = CLEAR */
    uint8_t handle, cell;   /* bitmap handle and cell, for BITMAPS */
    uint8_t tag, stencil;   /* tag and stencil buffer values */
    uint8_t reserved[3];
    uint32_t sampleAddress; /* RAM_G address of the bitmap sample, for BITMAPS */
} EvePixelSource;

uint8_t EvePeek(const EveChip* chip, uint32_t address); /* no clear-on-read */
size_t EveGetDisplayList(const EveChip* chip, int active, uint32_t* words, size_t max);
int EveDisassemble(uint32_t word, char* text, size_t size); /* length written */

/* EveWalkDisplayList: one line's walk of a display list, word by word, with the state each word leaves; read-only.
   `active` 1 walks the list being shown, 0 the pending one (the one EveGetDisplayList returns). The walk is the
   drawing's own (CALL / RETURN / JUMP, MACRO, SAVE / RESTORE_CONTEXT, the per-line command limit), started as a line
   starts: the graphics context reset, the bitmap handles as the drawing left them. A step per word executed, the
   stopping word included; a MACRO step carries the REG_MACRO word it ran (fromMacro = 1) at the MACRO's index.
   onStep returning non-zero stops the walk. Returns an EVE_WALK_ reason. Called with the chip paused or on the
   thread that advances it (a swap observer may call it); with drawing on a renderer thread it first waits for it. */
#define EVE_WALK_DISPLAY 0u        /* DISPLAY */
#define EVE_WALK_END_OF_LIST 1u    /* ran off the end of RAM_DL */
#define EVE_WALK_CALL_OVERFLOW 2u  /* CALL with the call stack full */
#define EVE_WALK_RETURN_AT_TOP 3u  /* RETURN at depth 0 */
#define EVE_WALK_COMMAND_LIMIT 4u  /* the per-line command limit */
#define EVE_WALK_STOPPED 5u        /* onStep asked to stop */
typedef struct EveDlStep
{
    uint32_t index;     /* RAM_DL word index */
    uint32_t word;      /* the word executed (for MACRO: the REG_MACRO word, fromMacro = 1) */
    uint8_t depth;      /* call depth after the word */
    uint8_t fromMacro;
    uint8_t primitive;  /* BEGIN in effect after the word, 0 none */
    uint8_t vertex;     /* 1: a VERTEX2F / VERTEX2II */
    uint8_t handle, cell;   /* a vertex: the ones it selects (VERTEX2II its own); else BITMAP_HANDLE / CELL */
    uint8_t vertexFormat;
    uint8_t format;         /* the handle's BITMAP_LAYOUT format */
    int32_t vertexX, vertexY;       /* a vertex: its position in 1/16 pixel, format and translate applied; else 0 */
    int32_t translateX, translateY; /* VERTEX_TRANSLATE_X / Y, 1/16 pixel */
    int32_t transform[6];           /* BITMAP_TRANSFORM_A..F, signed: A, B, D, E 8.8, C, F 15.8 */
    uint32_t source;                /* the handle's BITMAP_SOURCE */
    uint32_t stride, layoutHeight;  /* BITMAP_LAYOUT(_H), 0 read as 4096 bytes / 2048 rows */
    uint32_t width, height;         /* BITMAP_SIZE(_H), 0 read as 2048 */
} EveDlStep;
typedef int (*EveDlStepCallback)(void* user, const EveDlStep* step);
uint32_t EveWalkDisplayList(const EveChip* chip, int active, EveDlStepCallback onStep, void* user);
/* The same walk over a list the host kept (EveGetDisplayList words): words[0..count) stand for RAM_DL, the indexes
   from count on read as 0 (DISPLAY), so trailing zero words may be left out; count above 2048 is cut to 2048. A MACRO
   runs macro0 / macro1 (the REG_MACRO_0 / 1 kept with the words). The bitmap handles are the drawing's now, not
   those of the frame the words were shown in (with drawing on a renderer thread the walk waits for it). */
uint32_t EveWalkDisplayListWords(const EveChip* chip, const uint32_t* words, size_t count, uint32_t macro0,
                                 uint32_t macro1, EveDlStepCallback onStep, void* user);

/* RAM_G access per frame, in 256-byte blocks: what the drawing of the frame read (the bitmap texels its spans sample,
   their palettes, a text layout's characters and its font), what the host wrote over SPI and what the coprocessor
   wrote, between one frame event and the next. A block read and written in the same frame is a hazard: the write
   may land before or after the scan reaches it. Off by default; on, every line is drawn (no kept or repeated lines)
   on the CPU (EveSetGpuDrawing's lines are skipped while on) and the drawing marks its reads, which costs time. Rows are exact for every transform, columns are the span's
   texel range (a bounding box under a rotation); a REPEAT wraps them. Host configuration, not chip state.
   EveGetRamGAccess fills the last completed frame (with drawing on a renderer thread it first waits for it) and
   returns 1, or 0 when tracking is off or no frame completed since it was turned on. Bits: block k is bit (k % 8)
   of byte k / 8. */
#define EVE_RAMG_BLOCK_BYTES 256u
#define EVE_RAMG_BLOCKS 4096u /* 1 MB of RAM_G */
typedef struct EveRamGAccess
{
    uint64_t frame;          /* EveCompletedFrames when the frame ended */
    uint8_t drawn;           /* 1: the frame was drawn and its reads are known; 0: read[] is empty */
    uint8_t reserved[3];
    uint32_t readBlocks, hostWriteBlocks, coproWriteBlocks; /* blocks set in each map */
    uint32_t hostHazards, coproHazards;                     /* blocks both read and written, by each writer */
    uint8_t read[EVE_RAMG_BLOCKS / 8];
    uint8_t hostWrite[EVE_RAMG_BLOCKS / 8];
    uint8_t coproWrite[EVE_RAMG_BLOCKS / 8];
} EveRamGAccess;
int EveSetRamGAccessTracking(EveChip* chip, int on); /* 0 ok, -1 out of memory */
int EveGetRamGAccess(const EveChip* chip, EveRamGAccess* out);
void EveGetCoprocessor(const EveChip* chip, EveCoproView* out);
void EveGetLineCost(const EveChip* chip, uint32_t line, EveLineCost* out);
/* The metrics of the last completed frame; lineClocks (may be NULL) receives the cost of up to
 * maxLines lines, saturated at 65535. Returns the number of line costs written. */
size_t EveGetFrameMetrics(const EveChip* chip, EveFrameMetrics* out, uint16_t* lineClocks, size_t maxLines);

/* What drawing cost the host (wall time on the thread that draws: the renderer, or the caller's), not chip state:
 * never saved or restored, differs run to run. `last`: the last completed frame (valid = 1 when it was drawn), its
 * total, its worst line; `summary` (may be NULL): frames, sumNs, maxFrameNs, maxFrame since EveResetHostDrawStats.
 * lineNs (may be NULL) receives up to maxLines line times of `last`. Returns the number of line times written. */
typedef struct EveHostDrawStats
{
    uint64_t frame;       /* REG_FRAMES of `last` */
    uint32_t valid;
    uint32_t lines;       /* summary: the dearest frame's */
    uint64_t totalNs;     /* the lines of the frame */
    uint32_t worstLine;
    uint64_t worstLineNs;
    uint64_t frames;      /* summary: drawn frames counted */
    uint64_t sumNs;       /* summary: their totals */
    uint64_t maxFrameNs;  /* summary: the dearest frame */
    uint64_t maxFrame;    /* summary: its REG_FRAMES */
    uint64_t cpuNs;       /* the drawing thread's CPU time since the previous frame end (summary: all frames); the
                             renderer's (EveSetAsyncDrawing): drawing only; the emulation thread's: all it ran.
                             Line workers (EveSetDrawThreads) not counted. Wall time on Windows */
    uint64_t maxCpuNs;    /* summary: the frame that took the most CPU */
    uint64_t maxCpuFrame;
} EveHostDrawStats;
size_t EveGetHostDrawStats(const EveChip* chip, EveHostDrawStats* last, EveHostDrawStats* summary, uint32_t* lineNs,
                           size_t maxLines);
/* The line times of the summary's dearest frame (summary.lines of them; summary.worstLine / worstLineNs: its worst) */
size_t EveGetHostDrawMaxLines(const EveChip* chip, uint32_t* lineNs, size_t maxLines);
void EveResetHostDrawStats(EveChip* chip);

/* Lines drawn by `threads` threads, the drawing thread included (0, 1: that thread alone; at most 64). Lines that
 * replay the display list's recorded walk are spread over the others; the picture, REG_TAG, the line costs and the
 * metrics are the same as on one thread. With the renderer on (EveSetAsyncDrawing) the renderer's lines. A host
 * setting, not chip state (never saved). Returns the count in effect. */
uint32_t EveSetDrawThreads(EveChip* chip, uint32_t threads);
/* The threads the library starts for a chip: the renderer (EveSetAsyncDrawing, role "renderer"), the line workers
 * (EveSetDrawThreads, "lines"; the renderer's own with it on) and the thread that makes a GPU device
 * (EveSetGpuDrawing, "gpu"). `onStart` is called on each of them as it starts, before any work, so a host can name it
 * and set its scheduling: the thread that runs the chip waits for the renderer and the line workers every frame, and
 * a busy host that leaves them at the default priority stalls it (macOS wakes a default-QoS thread tens of
 * milliseconds late under load). Threads started before the call keep what they had. NULL: none. A host setting, not
 * chip state (never saved). */
typedef void (*EveThreadStartCallback)(void* user, const char* role);
void EveSetThreadStart(EveChip* chip, EveThreadStartCallback onStart, void* user);
/* Drawing on the GPU: a library built with EVE_GPU, and a Vulkan 1.1 device with 64-bit integers in shaders (the
 * Vulkan loader is looked for when this is turned on; none: the CPU draws). On: the lines that replay the display
 * list's recorded walk with the bitmap handles as they found them (most frames of most programs) are drawn by a
 * compute shader, the picture bit for bit the CPU's; the other lines, and a portrait orientation, on the CPU as
 * before. A frame's lines drawn on the GPU go to the GPU at the frame end, and reach the frame buffer without the
 * caller waiting for them: with the renderer before onFrame; without it when the host calls a barrier
 * (EveDrawingBarrier, EveFramesBarrier) or at the latest when the third frame after it goes to the GPU. A host without the
 * renderer that reads whole frames calls EveDrawingBarrier first; one that shows a frame stopped inside it, with the
 * renderer or without, too (it puts the lines drawn so far there).
 * The handles, REG_TAG and the touch's tag are as the CPU's drawing leaves them; the line costs of the lines drawn
 * on the GPU are not measured (EveGetLineCost and the frame metrics read valid = 0, as for a frame left undrawn).
 * With EveSetAsyncDrawing on, the renderer thread drives the GPU. A host setting, not chip state (never saved).
 * The first call looks for the device (once per process, tens of milliseconds); the device for the drawing is made on
 * a thread of its own from the first lines on, and the CPU draws until it is there.
 * Returns 1 when on; 0 when off or not available (EveLastError says why). Later the CPU takes over by itself: a device
 * that cannot be made, a GPU call that fails, a frame the GPU does not finish in time (the reason in
 * EveGetGpuDrawingStats' `failure`). */
int EveSetGpuDrawing(EveChip* chip, int on);
typedef struct EveGpuDrawingStats
{
    char device[256];     /* the GPU's name ("" before it drew) */
    uint64_t lines;       /* lines drawn on the GPU */
    uint64_t dispatches;  /* runs of lines */
    uint64_t submissions; /* command buffers submitted (a frame end, the frame buffer changing, a full staging area) */
    uint64_t pages;       /* 4 KB pages of RAM_G sent */
    uint64_t linesRead;   /* lines whose pixels changed, read back */
    uint64_t waitNs;      /* waiting for the GPU (wall time) */
    char failure[256];    /* "" while the GPU draws or its device is being made; else why the CPU draws instead: the
                             device could not be made, a GPU call failed or the GPU did not finish a frame in time (the lines of
                             the frames then on the GPU keep the frame buffer's pixels until the CPU draws them). Not
                             tried again until the host sets EveSetGpuDrawing again */
} EveGpuDrawingStats;
/* What the GPU drew since the chip was created. Never waits for the renderer: its counts are as of the last operation
   it finished, exact once it is idle (after a barrier). 1 when GPU drawing is on (also after a failure: see
   `failure`) */
int EveGetGpuDrawingStats(const EveChip* chip, EveGpuDrawingStats* out);
/* The frame in flight: visible lines the scan has passed so far, as of the last catch-up
 * (EveSetOutput catches up). Lines 0..n-1 of EveGetLineCost belong to this frame: valid
 * when drawn and measured, not valid when passed without drawing; lines from n on still
 * hold the previous frame's costs. 0 at a frame start and after a state restore; after the
 * last visible line, all of them until the next frame starts. */
uint32_t EveFrameLinesPassed(const EveChip* chip);
/* The soft budget: the hard budget minus `percent` (0..50, default 10). Host configuration,
 * not chip state: every frame block records the threshold it was measured with. */
void EveSetLineBudgetMargin(EveChip* chip, uint32_t percent);
int EveProbePixel(const EveChip* chip, uint32_t x, uint32_t y, EvePixelSource* out);

/* --- VDAC4 profile ----------------------------------------------------------------- *
 *
 * EVE_MODEL_VDAC4 differs from the FT812 where the board does:
 * - Power-up (EveCreate, EveReset): ACTIVE at once on the external clock x 8 (64 MHz with
 *   8 MHz), REG_ID reads 0x7C at once, RAM_G zero, the chip ID written, fonts not ready.
 * - RAM_G is 2 MB, or 3 MB after EveSetRamGLimit. In 2 MB mode 0x200000..0x2FFFFF is the
 *   ROM font image (EveConfig.romImage), read-only; in 3 MB mode it is RAM.
 * - The ROM reads 0 (ROM_FONTROOT too) until the host reports the font copy done
 *   (EveVdac4SetFontsReady). CMD_TEXT and CMD_NUMBER wait for usable font metrics up to
 *   6 s after the coprocessor reset, then draw with what they read.
 * - Core reset (RST_PULSE, clock switch, power-down) keeps RAM_DL and RAM_CMD; for 128
 *   clocks after it host reads return 0 and host writes are dropped.
 * - PALETTED8: one ARGB8888 entry per index (bytes B, G, R, A) at PALETTE_SOURCE & ~3.
 * - Coprocessor: the BL616 command set (CMD_PROGRESS, CMD_LOADIMAGE_BOX, CMD_IMAGEINFO,
 *   the 3D commands 0xFFFFFFA0..AF; CMD_SETFONT2, CMD_ROMFONT, CMD_PLAYVIDEO fault).
 * - A read of REG_INT_FLAGS keeps a display list swap that lands with the read.
 * The functions below have no effect on (and report the fixed values of) other models. */

#define EVE_VDAC4_RAMG_2MB 0x200000u
#define EVE_VDAC4_RAMG_3MB 0x300000u

/* RAM_G the bus sees, from the address 0. VDAC4: EVE_VDAC4_RAMG_2MB (default) or
   EVE_VDAC4_RAMG_3MB; other models accept only their own size. 0 = done. The limit is part
   of the saved state and survives EveReset (it is a board setting, FT_CFG bit 0). */
int EveSetRamGLimit(EveChip* chip, uint32_t bytes);
uint32_t EveRamGLimit(const EveChip* chip);
/* VDAC4: the ESP finished copying the ROM font image (ready = 1) or the FT core was loaded
   again (0). EveReset clears it. */
void EveVdac4SetFontsReady(EveChip* chip, int ready);
int EveVdac4FontsReady(const EveChip* chip);

#ifdef __cplusplus
}
#endif

#endif
