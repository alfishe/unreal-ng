/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The Ultra GS sound card (PicoGUS firmware mode 8) as a software device: the card's own portable firmware
 * code (core/src/3rdparty/ultrags/upstream, see VENDORED.md) behind an ISA port interface.
 *
 * Time is virtual. Every call that can change something takes "now" in microseconds, supplied by the caller and
 * never going back (an earlier value is taken as "no time passed"). The card runs its command dispatcher on an
 * 8 us grid while there is work and renders 128-frame quanta at 48 kHz at their start time, so the result does
 * not depend on how the caller splits the time into calls.
 *
 * A card is used by one thread at a time; different cards are independent and may run on different threads.
 */
#ifndef ULTRAGS_ULTRAGSCARD_H
#define ULTRAGS_ULTRAGSCARD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ULTRAGS_PSRAM_BYTES 0x800000u
#define ULTRAGS_PAGE_BYTES 4096u
#define ULTRAGS_PAGE_COUNT (ULTRAGS_PSRAM_BYTES / ULTRAGS_PAGE_BYTES)
#define ULTRAGS_SAMPLE_RATE 48000u
#define ULTRAGS_QUANTUM_FRAMES 128u
/* Rendered frames the card keeps for UltraGsFetch; when full, the oldest are dropped and counted. */
#define ULTRAGS_FIFO_FRAMES 8192u
#define ULTRAGS_DISPATCH_US 8u

/* Drives of the media player: 0..3 the logical units of the USB device, 4 the SD card of the board's own socket */
#define ULTRAGS_MEDIA_UNITS 5u
#define ULTRAGS_UNIT_SD 4u
#define ULTRAGS_SECTOR_BYTES 512u

typedef struct UltraGsCard UltraGsCard;

/* Which board the firmware runs on: it decides what storage there is. */
typedef enum UltraGsBoard
{
    UltraGsBoardPicoGus = 0, /* PicoGUS 2.0: a USB port, no SD socket */
    UltraGsBoardPicoMem = 1  /* PicoMEM 1.x: a microSD socket, no USB host */
} UltraGsBoard;

/* How long the storage takes, in microseconds; 0 = the defaults of the model (ultragscard.c). */
typedef struct UltraGsMediaTiming
{
    uint32_t usbCommandUs, usbSectorUs, sdSectorUs;
    uint32_t usbAttachUs, sdAttachUs; /* from plugging in to the firmware's seeing the medium */
} UltraGsMediaTiming;

/* A medium in one of the drives. "read" fills count * 512 bytes and returns false when the medium does not read.
 * It is called from inside UltraGsRead / Write / Advance, only while the drive holds the medium. */
typedef struct UltraGsDisk
{
    bool (*read)(void* context, uint32_t sector, uint8_t* out, unsigned count);
    void* context;
} UltraGsDisk;

/* What the real card keeps in its flash. */
typedef struct UltraGsConfig
{
    uint16_t basePort;    /* 0 = 0x2A0; invalid values fall back to 0x2A0 as the firmware does */
    uint16_t bulkAlias;   /* 0 or 0xFFFF = off */
    uint8_t mainVolume;   /* 0..100 */
    uint8_t oplVolume;    /* 0..100 */
    bool gsAliases;       /* also answer on #B3 / #BB */
    uint64_t sessionId;   /* the firmware takes a random one at boot */
    uint8_t board;        /* UltraGsBoard */
    bool noMedia;         /* the firmware without the media player: no drives, no MEDIA_* commands */
    UltraGsMediaTiming mediaTiming;
} UltraGsConfig;

/* For reports. Reading it changes nothing. */
typedef struct UltraGsStatus
{
    uint16_t basePort, bulkAlias;
    bool gsAliases;
    uint8_t mode;          /* PicoGUS mode, 8 */
    uint8_t bootState;     /* INFO boot state: 0 ready, 1 memory error, 2 busy, 3 audio error */
    uint8_t status;        /* BASE+1 */
    uint8_t lastError;     /* BASE+6 */
    uint8_t gsError;       /* BASE+7 */
    uint8_t gsStatus;      /* BASE+#1B */
    uint8_t frameState;    /* 0 idle, 1 receiving, 2 executing, 3 reply, 4 fault, 5 cancel */

    uint32_t poolBytes, freeBytes, largestFreeBytes;
    uint16_t objectCount;
    uint64_t sessionId;
    uint8_t memoryError, audioError;
    bool transferActive;

    uint8_t musicState;    /* 0 none, 1 playing, 2 paused, 3 ended, 4 failed */
    uint8_t musicKind;     /* 1 PCM, 2 tracker module, 4 stream */
    uint16_t musicId, musicHandle, musicChannels, songLength;
    bool isS3m;
    uint16_t trackOrder;
    uint8_t trackRow, trackTick, trackSpeed, trackBpm;
    uint16_t voicesInUse, effectCount;
    uint8_t musicMaster, effectsMaster, mainVolume;

    uint64_t timeUs;
    uint64_t framesRendered;
    uint32_t framesBuffered;
    uint64_t framesDropped;
} UltraGsStatus;

/* The media player, for reports. Reading it changes nothing. */
typedef struct UltraGsMediaStatus
{
    bool fitted;          /* the firmware has the player */
    uint8_t board;        /* UltraGsBoard */
    struct
    {
        uint8_t state;      /* 0 empty, 1 present, 2 mounted, 3 no readable volume */
        uint8_t usb;
        uint8_t filesystem; /* 1 FAT12, 2 FAT16, 3 FAT32, 4 exFAT */
        uint16_t changes;   /* insertions and removals */
        uint32_t sectors;
    } unit[ULTRAGS_MEDIA_UNITS];

    uint8_t state;        /* 0 idle, 1 ready, 2 playing, 3 paused, 4 ended, 5 failed, 6 buffering */
    uint8_t reason;       /* MEDIA_STATE.reason */
    bool open, fromHost;
    uint8_t format;       /* 0 none, 1 MP3, 2 FLAC */
    uint8_t trackUnit, channels, bits;
    uint32_t rate, bitrate, positionMs, durationMs, badFrames;
    char text[3][64];     /* title, artist, album; CP866 */
    uint32_t bufferedBytes, bufferBytes, underruns;

    bool loading;         /* MEDIA_LOAD: a module on its way into sample memory */
    uint32_t loadedBytes, loadBytes;

    uint32_t decodedFrames, decodeUs, decodeMaxUs, readBytes, readUs, readMaxUs, readRetries;
} UltraGsMediaStatus;

/* "psram" is ULTRAGS_PSRAM_BYTES owned by the caller and outliving the card; its content is left as it is.
 * "config" may be NULL (factory settings). Returns NULL when out of memory or psram is NULL. */
UltraGsCard* UltraGsCreate(const UltraGsConfig* config, uint8_t* psram);
void UltraGsDestroy(UltraGsCard* card);
/* Power-on state of the firmware with the settings last saved to its flash (at first: the ones given at creation); PSRAM content, virtual time and rendered
 * frames not yet fetched stay. */
void UltraGsReset(UltraGsCard* card, uint64_t now);

/* "port" is the ISA I/O address: BASE..BASE+31, the bulk alias, #B3 / #BB with the GS alias on, #388 / #389
 * (OPL2) and #1D0..#1D2 (PicoGUS configuration). */
bool UltraGsDecodes(const UltraGsCard* card, uint16_t port);
void UltraGsWrite(UltraGsCard* card, uint64_t now, uint16_t port, uint8_t value);
uint8_t UltraGsRead(UltraGsCard* card, uint64_t now, uint16_t port);
/* What UltraGsRead would return at the card's current time, with no side effect at all. */
uint8_t UltraGsPeek(const UltraGsCard* card, uint16_t port);

void UltraGsAdvance(UltraGsCard* card, uint64_t now);

/* Takes up to "frames" rendered stereo frames (interleaved S16 L, R) and returns how many. A quantum is rendered
 * at its start time, so after UltraGsAdvance(now) at least now * 48000 / 1000000 frames have been produced. */
size_t UltraGsFetch(UltraGsCard* card, int16_t* out, size_t frames);

void UltraGsGetStatus(const UltraGsCard* card, UltraGsStatus* out);

void UltraGsGetMedia(const UltraGsCard* card, UltraGsMediaStatus* out);
/* Whether the board has that drive and the firmware uses it */
bool UltraGsHasUnit(const UltraGsCard* card, unsigned unit);
/* A medium of "sectors" 512-byte sectors goes into a drive (the firmware sees it after the attach time) or, with
 * disk == NULL, out of it. The medium itself is the caller's and not part of a saved state: after UltraGsLoad call
 * this again; a drive that already holds "sectors" in that state just gets its reader back, without a change. */
void UltraGsSetDisk(UltraGsCard* card, uint64_t now, unsigned unit, const UltraGsDisk* disk, uint32_t sectors);

/* One bit per ULTRAGS_PAGE_BYTES page written since the last clear: ULTRAGS_PAGE_COUNT / 64 words. */
const uint64_t* UltraGsDirtyPages(const UltraGsCard* card);
void UltraGsClearDirtyPages(UltraGsCard* card);

/* The complete card except PSRAM and the media in its drives, which the caller saves (see the dirty pages). The blob holds no pointers and
 * is valid for the same build only. UltraGsSave returns UltraGsStateSize(), or 0 if "size" is too small.
 * UltraGsLoad returns false and changes nothing when the blob does not fit this build. */
size_t UltraGsStateSize(const UltraGsCard* card);
size_t UltraGsSave(UltraGsCard* card, uint8_t* out, size_t size);
bool UltraGsLoad(UltraGsCard* card, const uint8_t* in, size_t size);

#ifdef __cplusplus
}
#endif
#endif
