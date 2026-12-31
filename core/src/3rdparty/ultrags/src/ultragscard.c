/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The hardware around the vendored Ultra GS firmware code: what sw/picogus.cpp (the configuration ports),
 * ug_play.cpp (the core1 loop), ug_maintenance.cpp (settings save) and ug_psram.c (the PSRAM driver) do on the
 * RP2040, on virtual time and a plain array. The media player's hardware: ug_media_hal.inc.
 */
#include "ultrags/ultragscard.h"

#include <stdlib.h>
#include <string.h>

#include "../upstream/common/picogus.h"
#include "../upstream/sw/multifw/ug_catalog.h"
#include "ug_config.h"
#include "ug_current.h"
#include "ug_minimal.h"
#include "ug_opl.h"
#include "ug_psram.h"
#include "ug_s4.h"
#include "ug_storage.h"
#include "um_player.h"
#include "pico/stdlib.h"

#define UG_STATE_MAGIC 0x53475355u /* "USGS" */
#define UG_STATE_VERSION 2u
#define UG_MODE 8u

UG_THREAD_LOCAL ug_modules *ug_current;
bool ug_psram_dma_fault; /* a DMA timeout on the card; never set here */

static const char ugFirmwareString[] = "pg-ultrags (emulated) 7bc87e969f";

/* Everything of the HAL that changes at run time, saved as one block. */
typedef struct
{
    uint64_t timeUs;
    uint64_t framesRendered, framesBase; /* base: frames before the last reset */
    uint64_t fifoRead, fifoWrite, framesDropped;
    uint32_t resetCount;
    uint8_t controlActive, selector, stringIndex, rebootRequested;
    Settings flash; /* what the last SAVE left: a restart begins with it */
    int16_t fifo[ULTRAGS_FIFO_FRAMES * 2];
    /* the media player's task and drives (ug_media_hal.inc) */
    uint64_t mediaBusyUntil, mediaIdleUntil;
    uint64_t diskSeenAt[ULTRAGS_MEDIA_UNITS]; /* when the firmware notices the medium, 0 = it has */
    uint32_t diskSectors[ULTRAGS_MEDIA_UNITS];
    uint32_t mediaStepUs; /* time used up inside the running step */
    uint8_t mediaHeld;    /* a served request waits for mediaBusyUntil */
} ug_hal_state;

struct UltraGsCard
{
    ug_modules modules;
    ug_config cfg;
    Settings settings;
    UltraGsConfig config;
    ug_psram_t psram;
    uint8_t *memory;
    uint64_t dirty[ULTRAGS_PAGE_COUNT / 64];
    UltraGsDisk disk[ULTRAGS_MEDIA_UNITS];
    ug_hal_state hal;
};

typedef struct
{
    uint32_t magic, version, halSize, settingsSize, configSize, storageSize, minimalSize, oplSize, mediaSize;
} ug_state_header;

/* The current card, for the duration of one public call. */
static UltraGsCard *ugCard(void) { return (UltraGsCard *)ug_current; }

static ug_modules *ugEnter(const UltraGsCard *card)
{
    ug_modules *previous = ug_current;
    ug_current = (ug_modules *)&card->modules;
    return previous;
}

static void ugLeave(ug_modules *previous) { ug_current = previous; }

uint32_t ug_hal_time_us_32(void) { return (uint32_t)ugCard()->hal.timeUs; }

/* region <PSRAM> */

static int ugBounds(const ug_psram_t *ps, uint32_t offset, uint32_t len)
{
    return !ps->up || len > UG_PSRAM_CHUNK || offset > ps->pool_bytes || len > ps->pool_bytes - offset;
}

int ug_psram_read(ug_psram_t *ps, uint32_t offset, uint8_t *dst, uint32_t len)
{
    if (!ps || !dst || ugBounds(ps, offset, len))
        return -1;
    memcpy(dst, ugCard()->memory + offset, len);
    return 0;
}

int ug_psram_write(ug_psram_t *ps, uint32_t offset, const uint8_t *src, uint32_t len)
{
    if (!ps || !src || ugBounds(ps, offset, len))
        return -1;
    UltraGsCard *card = ugCard();
    memcpy(card->memory + offset, src, len);
    if (len)
    {
        for (uint32_t page = offset / ULTRAGS_PAGE_BYTES; page <= (offset + len - 1) / ULTRAGS_PAGE_BYTES; page++)
            card->dirty[page / 64] |= (uint64_t)1 << (page % 64);
    }
    return 0;
}

int ug_psram_read_id(ug_psram_t *ps, uint8_t id[3])
{
    (void)ps;
    id[0] = 0x0d; /* AP Memory, known good die, 8 MiB: the part on the card */
    id[1] = 0x5d;
    id[2] = 0x40;
    return 0;
}

int ug_psram_recover(ug_psram_t *ps)
{
    (void)ps;
    return 0;
}

/* endregion </PSRAM> */

/* region <Scheduler> */

static uint64_t ugQuantumTime(uint64_t firstFrame)
{
    /* ceil(firstFrame * 1000000 / 48000) = ceil(firstFrame * 125 / 6) */
    return (firstFrame * 125u + 5u) / 6u;
}

static void ugCountFrames(const UltraGsCard *card)
{
    uint64_t played = card->hal.timeUs * 6u / 125u;
    ug_storage_audio((uint32_t)(played > card->hal.framesBase ? played - card->hal.framesBase : 0), 0);
}

static void ugDispatch(UltraGsCard *card)
{
    ugCountFrames(card);
    ug_minimal_poll((uint32_t)card->hal.timeUs);
    /* ug_maintenance_poll(): a SAVE has to find the card idle; the write itself cannot fail here. */
    if (ug_config_busy(&card->cfg))
    {
        bool idle = ug_minimal_idle();
        if (idle)
        {
            if (card->modules.media_fitted)
                ug_storage_media_reset(); /* ug_save_prepare(): the write takes the decoder's memory */
            card->hal.flash = card->cfg.save_snapshot;
        }
        ug_config_save_done(&card->cfg, idle);
    }
    ug_minimal_dispatch();
}

static void ugRenderQuantum(UltraGsCard *card)
{
    int16_t samples[ULTRAGS_QUANTUM_FRAMES * 2];
    ugCountFrames(card);
    ug_storage_render(samples, ULTRAGS_QUANTUM_FRAMES);
    ug_hal_state *hal = &card->hal;
    for (unsigned i = 0; i < ULTRAGS_QUANTUM_FRAMES; i++)
    {
        unsigned slot = (unsigned)(hal->fifoWrite % ULTRAGS_FIFO_FRAMES);
        hal->fifo[slot * 2] = samples[i * 2];
        hal->fifo[slot * 2 + 1] = samples[i * 2 + 1];
        hal->fifoWrite++;
    }
    if (hal->fifoWrite - hal->fifoRead > ULTRAGS_FIFO_FRAMES)
    {
        hal->framesDropped += hal->fifoWrite - hal->fifoRead - ULTRAGS_FIFO_FRAMES;
        hal->fifoRead = hal->fifoWrite - ULTRAGS_FIFO_FRAMES;
    }
    hal->framesRendered += ULTRAGS_QUANTUM_FRAMES;
}

static uint64_t ugMediaDue(const UltraGsCard *card);
static void ugMediaStep(UltraGsCard *card);

/* Quanta due at or before "now", dispatch steps on the grid points after the current time while there is work.
 * A quantum goes first when both fall on the same microsecond, a step of the media player second. */
static void ugRun(UltraGsCard *card, uint64_t now)
{
    ug_hal_state *hal = &card->hal;
    if (now < hal->timeUs)
        now = hal->timeUs;
    for (;;)
    {
        uint64_t quantum = ugQuantumTime(hal->framesRendered);
        uint64_t step = (hal->timeUs / ULTRAGS_DISPATCH_US + 1) * ULTRAGS_DISPATCH_US;
        bool work = step <= now && (ug_minimal_work() || ug_config_busy(&card->cfg));
        uint64_t media = ugMediaDue(card);
        if (media < hal->timeUs)
            media = hal->timeUs;
        if (quantum <= now && quantum <= media && (!work || quantum <= step))
        {
            if (quantum > hal->timeUs)
                hal->timeUs = quantum;
            ugRenderQuantum(card);
            /* The firmware's loop dispatches right after refilling the audio. */
            ugDispatch(card);
        }
        else if (media <= now && (!work || media <= step))
        {
            hal->timeUs = media;
            ugMediaStep(card);
        }
        else if (work)
        {
            hal->timeUs = step;
            ugDispatch(card);
        }
        else
            break;
    }
    hal->timeUs = now;
}

/* endregion </Scheduler> */

/* region <Media player> */

#include "ug_media_hal.inc"

/* endregion </Media player> */

/* region <Firmware start> */

static void ugDefaultSettings(UltraGsCard *card)
{
    Settings *s = &card->settings;
    memset(s, 0, sizeof(*s));
    s->magic = SETTINGS_MAGIC;
    s->version = SETTINGS_VERSION;
    s->startupMode = UG_MODE;
    s->Volume.mainVol = card->config.mainVolume;
    s->Volume.oplVol = card->config.oplVolume;
    s->UltraGS.basePort = card->config.basePort ? card->config.basePort : 0x2A0;
    s->UltraGS.bulkAlias = card->config.bulkAlias ? card->config.bulkAlias : 0xFFFF;
}

static void ugApplyVolumes(const UltraGsCard *card)
{
    ug_storage_main_volume(card->settings.Volume.mainVol);
    ug_opl_volume(card->settings.Volume.oplVol);
}

/* The firmware catalogue a combined UF2 carries in flash. Only the Ultra GS image (mode 8) is installed: the other
 * PicoGUS modes are not emulated, so UGCFG lists them as absent and refuses to switch to them. */
static void ugCatalog(uint8_t catalog[UG_CATALOG_SIZE])
{
    memset(catalog, 0, UG_CATALOG_SIZE);
    memcpy(catalog, "UGCF\1\0\10\20", 8);
    ug_put32(catalog + 8, UG_CATALOG_SIZE);
    for (unsigned i = 0; i < 8; i++)
        catalog[16 + 16 * i] = (uint8_t)(i + 1);
    uint8_t *record = catalog + 16 + 16 * (UG_MODE - 1);
    record[1] = 1; /* installed */
    ug_put32(record + 4, UG_IMAGE_START);
    ug_put32(record + 8, 0x10000u); /* nominal size and checksum: no image is behind them */
    ug_put32(record + 12, 0);
    ug_put32(catalog + 144, ug_crc32(catalog, 144));
}

/* What play_ultrags() does before its loop; the memory probe is replaced by its known result. */
static void ugBoot(UltraGsCard *card)
{
    memset(card->modules.storage, 0, ug_storage_state_size());
    ug_storage_state_init();
    memset(card->modules.minimal, 0, ug_minimal_state_size());
    memset(&card->cfg, 0, sizeof(card->cfg));
    memset(card->modules.opl, 0, ug_opl_state_size());
    ug_opl_state_init();
    card->hal.controlActive = card->hal.selector = card->hal.stringIndex = card->hal.rebootRequested = 0;

    memset(&card->psram, 0, sizeof(card->psram));
    card->psram.up = true;
    card->psram.divider256 = 256;
    card->psram.pool_bytes = ULTRAGS_PSRAM_BYTES;

    card->settings = card->hal.flash;
    uint8_t catalog[UG_CATALOG_SIZE];
    ugCatalog(catalog);
    ug_config_init(&card->cfg, &card->settings, UG_MODE, catalog, UG_HANDOFF_MAGIC,
                   (1u << 24) | (UG_MODE << 8) | UG_MODE, 1u << UG_MODE); /* what the bootloader hands over */
    card->cfg.aliases = card->config.gsAliases;
    ug_minimal_init();
    ug_storage_bind(&card->psram, card->config.sessionId + card->hal.resetCount);
    ug_storage_publish(ULTRAGS_PSRAM_BYTES, 0, 0);
    ugApplyVolumes(card);
    ugMediaBoot(card);
}

UltraGsCard *UltraGsCreate(const UltraGsConfig *config, uint8_t *psram)
{
    if (!psram)
        return NULL;
    UltraGsCard *card = (UltraGsCard *)calloc(1, sizeof(*card));
    if (!card)
        return NULL;
    card->modules.storage = (struct ug_storage_state *)calloc(1, ug_storage_state_size());
    card->modules.minimal = (struct ug_minimal_state *)calloc(1, ug_minimal_state_size());
    card->modules.opl = (struct ug_opl_state *)calloc(1, ug_opl_state_size());
    card->modules.media = (struct ug_media_state *)calloc(1, ug_media_state_size());
    card->modules.cfg = &card->cfg;
    card->modules.psram = &card->psram;
    card->memory = psram;
    if (!card->modules.storage || !card->modules.minimal || !card->modules.opl || !card->modules.media)
    {
        UltraGsDestroy(card);
        return NULL;
    }
    if (config)
        card->config = *config;
    else
    {
        card->config.mainVolume = 100;
        card->config.oplVolume = 100;
    }
    card->modules.media_fitted = !card->config.noMedia;
    ug_modules *previous = ugEnter(card);
    ugDefaultSettings(card);
    card->hal.flash = card->settings;
    ugBoot(card);
    ugLeave(previous);
    return card;
}

void UltraGsDestroy(UltraGsCard *card)
{
    if (!card)
        return;
    free(card->modules.storage);
    free(card->modules.minimal);
    free(card->modules.opl);
    free(card->modules.media);
    free(card);
}

static void ugRestart(UltraGsCard *card)
{
    card->hal.resetCount++;
    card->hal.framesBase = card->hal.timeUs * 6u / 125u;
    ugBoot(card);
}

void UltraGsReset(UltraGsCard *card, uint64_t now)
{
    ug_modules *previous = ugEnter(card);
    ugRun(card, now);
    ugRestart(card);
    ugLeave(previous);
}

/* endregion </Firmware start> */

/* region <Configuration ports (sw/picogus.cpp)> */

static bool ugOwnSelector(const UltraGsCard *card, uint8_t selector)
{
    return ug_config_selector(selector) || (selector == CMD_OPLPORT && card->cfg.active == UG_MODE);
}

/* select_picogus(): the selectors the UltraGS build knows; any other one locks the interface again. */
static void ugSelect(UltraGsCard *card, uint8_t value)
{
    card->hal.selector = value;
    ug_config_select(&card->cfg, value);
    if (ug_config_selector(value) || ug_config_busy(&card->cfg))
        return;
    if (value == CMD_FWSTRING)
        card->hal.stringIndex = 0;
    bool known = value <= CMD_CMSPORT || value == CMD_JOYEN || (value >= CMD_GUSBUF && value <= CMD_GUS44K) ||
                 value == CMD_WTVOL || value == CMD_MPUDELAY || value == CMD_MPUFAKE ||
                 (value >= CMD_OPLWAIT && value <= CMD_SBOPTS) || (value >= CMD_MOUSEPORT && value <= CMD_MOUSESEN) ||
                 (value >= CMD_NE2KPORT && value <= CMD_WIFISTAT) || (value >= CMD_CDPORT && value <= CMD_CDAUTOADV) ||
                 (value >= CMD_MAINVOL && value <= CMD_PSGVOL) || (value >= CMD_DEFAULTS && value <= CMD_REBOOT) ||
                 value == CMD_HWTYPE || value == CMD_FLASH;
    if (!known)
        card->hal.controlActive = 0;
}

static void ugConfigWrite(UltraGsCard *card, uint16_t port, uint8_t value)
{
    ug_hal_state *hal = &card->hal;
    if (port == CONTROL_PORT)
    {
        if (value == 0xCC)
            hal->controlActive = 1;
        else if (hal->controlActive)
            ugSelect(card, value);
        return;
    }
    if (!hal->controlActive || ug_config_busy(&card->cfg))
        return;
    if (port == DATA_PORT_LOW)
    {
        if (ugOwnSelector(card, hal->selector))
            ug_config_write(&card->cfg, false, value, ug_minimal_idle());
        return;
    }
    if (ugOwnSelector(card, hal->selector) || hal->selector == CMD_BOOTMODE || hal->selector == CMD_SAVE)
    {
        bool idle = hal->selector == CMD_UG_GS_ALIASES ? ug_minimal_gs_idle() : ug_minimal_idle();
        ug_config_write(&card->cfg, true, value, idle);
        return;
    }
    switch (hal->selector)
    {
        case CMD_REBOOT:
            hal->rebootRequested = 1;
            break;
        case CMD_DEFAULTS:
            if (!ug_minimal_idle())
            {
                card->cfg.result = 5;
                break;
            }
            ugDefaultSettings(card);
            ugApplyVolumes(card);
            break;
        case CMD_MAINVOL:
            card->settings.Volume.mainVol = value;
            ug_storage_main_volume(value);
            break;
        case CMD_OPLVOL:
            card->settings.Volume.oplVol = value;
            ug_opl_volume(value);
            break;
        case CMD_FLASH:
            card->cfg.result = 0x14; /* there is no flash to write */
            break;
        default:
            break;
    }
}

static uint8_t ugConfigRead(UltraGsCard *card, uint16_t port, bool peek)
{
    ug_hal_state *hal = &card->hal;
    if (port == CONTROL_PORT)
        return hal->selector;
    bool high = port == DATA_PORT_HIGH;
    if (ugOwnSelector(card, hal->selector))
    {
        uint16_t index = card->cfg.index;
        uint8_t value = ug_config_read(&card->cfg, high);
        if (peek)
            card->cfg.index = index;
        return value;
    }
    if (!high)
        return 0;
    switch (hal->selector)
    {
        case CMD_MAGIC:
            return 0xDD;
        case CMD_PROTOCOL:
            return PICOGUS_PROTOCOL_VER;
        case CMD_FWSTRING:
        {
            uint8_t value = (uint8_t)ugFirmwareString[hal->stringIndex];
            if (!peek)
                hal->stringIndex = value ? (uint8_t)(hal->stringIndex + 1) : 0;
            return value;
        }
        case CMD_BOOTMODE:
            return card->settings.startupMode;
        case CMD_MAINVOL:
            return card->settings.Volume.mainVol;
        case CMD_OPLVOL:
            return card->settings.Volume.oplVol;
        case CMD_HWTYPE:
            return card->config.board == UltraGsBoardPicoMem ? PICO_BASED : PICOGUS_2;
        default:
            return 0xFF;
    }
}

/* endregion </Configuration ports> */

/* region <ISA> */

static bool ugIsConfigPort(uint16_t port) { return port >= CONTROL_PORT && port <= DATA_PORT_HIGH; }
static bool ugIsOplPort(uint16_t port) { return port == UG_OPL_PORT || port == UG_OPL_PORT + 1; }

bool UltraGsDecodes(const UltraGsCard *card, uint16_t port)
{
    ug_modules *previous = ugEnter(card);
    bool decodes = ugIsConfigPort(port) || ugIsOplPort(port) || ug_minimal_port(port);
    ugLeave(previous);
    return decodes;
}

void UltraGsWrite(UltraGsCard *card, uint64_t now, uint16_t port, uint8_t value)
{
    ug_modules *previous = ugEnter(card);
    ugRun(card, now);
    if (ugIsConfigPort(port))
    {
        ugConfigWrite(card, port, value);
        if (card->hal.rebootRequested)
            ugRestart(card);
    }
    else if (ugIsOplPort(port))
    {
        /* A full register queue stalls the bus on the card until the next render drains it. Here that quantum
         * is rendered ahead of its time; the following ones keep theirs. */
        if (!ug_config_busy(&card->cfg) && !ug_opl_write(port, value, (uint32_t)card->hal.timeUs))
        {
            ugRenderQuantum(card);
            ug_opl_write(port, value, (uint32_t)card->hal.timeUs);
        }
    }
    else if (ug_minimal_port(port))
        ug_minimal_write(port, value, (uint32_t)card->hal.timeUs);
    ugLeave(previous);
}

uint8_t UltraGsRead(UltraGsCard *card, uint64_t now, uint16_t port)
{
    ug_modules *previous = ugEnter(card);
    ugRun(card, now);
    uint8_t value = 0xFF;
    if (ugIsConfigPort(port))
        value = ugConfigRead(card, port, false);
    else if (port == UG_OPL_PORT)
        value = ug_opl_status((uint32_t)card->hal.timeUs);
    else if (ug_minimal_port(port))
        value = ug_minimal_read(port);
    ugLeave(previous);
    return value;
}

uint8_t UltraGsPeek(const UltraGsCard *card, uint16_t port)
{
    ug_modules *previous = ugEnter(card);
    uint8_t value = 0xFF;
    if (ugIsConfigPort(port))
        value = ugConfigRead((UltraGsCard *)card, port, true);
    else if (port == UG_OPL_PORT)
        value = ug_opl_peek_status((uint32_t)card->hal.timeUs);
    else if (ug_minimal_port(port))
        value = ug_minimal_peek(ug_minimal_decode_port(port));
    ugLeave(previous);
    return value;
}

void UltraGsAdvance(UltraGsCard *card, uint64_t now)
{
    ug_modules *previous = ugEnter(card);
    ugRun(card, now);
    ugLeave(previous);
}

/* endregion </ISA> */

size_t UltraGsFetch(UltraGsCard *card, int16_t *out, size_t frames)
{
    ug_hal_state *hal = &card->hal;
    size_t count = (size_t)(hal->fifoWrite - hal->fifoRead);
    if (count > frames)
        count = frames;
    for (size_t i = 0; i < count; i++)
    {
        unsigned slot = (unsigned)(hal->fifoRead % ULTRAGS_FIFO_FRAMES);
        out[i * 2] = hal->fifo[slot * 2];
        out[i * 2 + 1] = hal->fifo[slot * 2 + 1];
        hal->fifoRead++;
    }
    return count;
}

void UltraGsGetStatus(const UltraGsCard *card, UltraGsStatus *out)
{
    ug_modules *previous = ugEnter(card);
    memset(out, 0, sizeof(*out));
    out->basePort = card->settings.UltraGS.basePort;
    out->bulkAlias = card->settings.UltraGS.bulkAlias;
    out->gsAliases = ug_config_aliases(&card->cfg);
    out->mode = card->cfg.active;
    ug_minimal_report(out);
    ug_storage_report(out);
    out->timeUs = card->hal.timeUs;
    out->framesRendered = card->hal.framesRendered;
    out->framesBuffered = (uint32_t)(card->hal.fifoWrite - card->hal.fifoRead);
    out->framesDropped = card->hal.framesDropped;
    ugLeave(previous);
}

const uint64_t *UltraGsDirtyPages(const UltraGsCard *card) { return card->dirty; }

void UltraGsClearDirtyPages(UltraGsCard *card) { memset(card->dirty, 0, sizeof(card->dirty)); }

/* region <Save / load> */

static ug_state_header ugHeader(void)
{
    ug_state_header h = {UG_STATE_MAGIC,
                         UG_STATE_VERSION,
                         (uint32_t)sizeof(ug_hal_state),
                         (uint32_t)sizeof(Settings),
                         (uint32_t)sizeof(ug_config),
                         (uint32_t)ug_storage_state_size(),
                         (uint32_t)ug_minimal_state_size(),
                         (uint32_t)ug_opl_state_size(),
                         (uint32_t)ug_media_state_size()};
    return h;
}

size_t UltraGsStateSize(const UltraGsCard *card)
{
    (void)card;
    ug_state_header h = ugHeader();
    return sizeof(h) + (size_t)h.halSize + h.settingsSize + h.configSize + h.storageSize + h.minimalSize + h.oplSize +
           h.mediaSize;
}

size_t UltraGsSave(UltraGsCard *card, uint8_t *out, size_t size)
{
    size_t need = UltraGsStateSize(card);
    if (!out || size < need)
        return 0;
    ug_modules *previous = ugEnter(card);
    ug_state_header h = ugHeader();
    memcpy(out, &h, sizeof(h));
    out += sizeof(h);
    memcpy(out, &card->hal, sizeof(card->hal));
    out += h.halSize;
    memcpy(out, &card->settings, sizeof(card->settings));
    out += h.settingsSize;
    card->cfg.settings = NULL;
    memcpy(out, &card->cfg, sizeof(card->cfg));
    card->cfg.settings = &card->settings;
    out += h.configSize;
    ug_storage_state_save(out);
    out += h.storageSize;
    ug_minimal_state_save(out);
    out += h.minimalSize;
    ug_opl_state_save(out);
    out += h.oplSize;
    ug_media_state_save(out);
    ugLeave(previous);
    return need;
}

bool UltraGsLoad(UltraGsCard *card, const uint8_t *in, size_t size)
{
    ug_state_header h = ugHeader();
    if (!in || size != UltraGsStateSize(card) || memcmp(in, &h, sizeof(h)))
        return false;
    ug_modules *previous = ugEnter(card);
    in += sizeof(h);
    memcpy(&card->hal, in, sizeof(card->hal));
    in += h.halSize;
    memcpy(&card->settings, in, sizeof(card->settings));
    in += h.settingsSize;
    memcpy(&card->cfg, in, sizeof(card->cfg));
    card->cfg.settings = &card->settings;
    in += h.configSize;
    ug_storage_state_load(in);
    in += h.storageSize;
    ug_minimal_state_load(in);
    in += h.minimalSize;
    ug_opl_state_load(in);
    in += h.oplSize;
    ug_media_state_load(in);
    ugLeave(previous);
    return true;
}

/* endregion </Save / load> */
