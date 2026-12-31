/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The hardware around the media player, included by ultragscard.c: what sw/ultrags/media/um_board.c, um_usb.c and
 * um_sd_rp2040.c do on the card, on virtual time.
 *
 * On the card the player is a task on core 1 that gives way to the audio while it waits for a sector or decodes.
 * Here one step of it (serve a request, decode a frame, load a block) runs at once and then keeps the task busy for
 * as long as it takes on the card:
 *  - storage: time per command and per sector (UltraGsMediaTiming);
 *  - decoding: the share of the core measured for the linked firmware image in a Cortex-M0+ emulator at 370 MHz
 *    (MEDIA-README.md of the firmware: the whole task takes 18-21 % for MP3 128-320 kbit/s, 14-16 % for 16-bit and
 *    25 % at 48 kHz for 24-bit FLAC), with 13 % of the core gone to the sound renderer beside it.
 * The answer of a request becomes visible when its time is over; the sound of a frame is in the ring from the start
 * of its decoding, a few milliseconds early against a ring of seconds.
 */

/* Not measured on a card. USB full speed, bulk only: the command, data and status stages wait for the task's turn
 * and a frame each; about 1 MB/s inside the data stage. SD: a 24 MHz SPI block (0.17 ms) plus the card's access
 * time. */
#define UG_USB_COMMAND_US 1000u
#define UG_USB_SECTOR_US 500u
#define UG_SD_SECTOR_US 400u
/* Enumeration and the first look at the drive (um_usb.c asks one drive every 400 ms); the SD socket is looked at
 * once a second (um_sd_rp2040.c). */
#define UG_USB_ATTACH_US 700000u
#define UG_SD_ATTACH_US 500000u
/* busy_wait_ms(250) in main() comes before all of it */
#define UG_BOOT_US 250000u
/* The task looks again after a pass of the main loop when it had nothing to do: here one audio quantum. */
#define UG_MEDIA_IDLE_US 2667u
#define UG_TASK_SHARE_PERMILLE 870u

static uint32_t ugOr(uint32_t value, uint32_t fallback) { return value ? value : fallback; }

bool um_yield(void) { return false; } /* time does not pass inside a step */
uint32_t um_time_us(void) { return (uint32_t)(ugCard()->hal.timeUs + ugCard()->hal.mediaStepUs); }
void um_disk_poll(void) {}
void um_disk_stats(uint32_t out[5]) { memset(out, 0, 5 * sizeof(out[0])); }

static bool ugHasUnit(const UltraGsCard *card, unsigned unit)
{
    if (!card->modules.media_fitted)
        return false;
    return card->config.board == UltraGsBoardPicoMem ? unit == UM_UNIT_SD : unit < UM_UNIT_SD;
}

uint8_t um_disk_ports(void) { return ugCard()->config.board == UltraGsBoardPicoMem ? 2 : 1; }

int um_disk_read(unsigned unit, uint32_t lba, uint8_t *dst, unsigned count)
{
    UltraGsCard *card = ugCard();
    const UltraGsMediaTiming *t = &card->config.mediaTiming;
    if (unit >= UM_UNITS || !card->hal.diskSectors[unit] || !card->disk[unit].read)
        return UM_E_GONE;
    if (unit == UM_UNIT_SD)
        card->hal.mediaStepUs += ugOr(t->sdSectorUs, UG_SD_SECTOR_US) * count;
    else
        card->hal.mediaStepUs += ugOr(t->usbCommandUs, UG_USB_COMMAND_US) + ugOr(t->usbSectorUs, UG_USB_SECTOR_US) * count;
    return card->disk[unit].read(card->disk[unit].context, lba, dst, count) ? UM_OK : UM_E_IO;
}

static uint64_t ugAttachUs(const UltraGsCard *card, unsigned unit)
{
    const UltraGsMediaTiming *t = &card->config.mediaTiming;
    return unit == UM_UNIT_SD ? ugOr(t->sdAttachUs, UG_SD_ATTACH_US) : ugOr(t->usbAttachUs, UG_USB_ATTACH_US);
}

/* um_board_init(): the media that are plugged in are found again. */
static void ugMediaBoot(UltraGsCard *card)
{
    ug_hal_state *hal = &card->hal;
    ug_media_state_init();
    hal->mediaBusyUntil = hal->mediaIdleUntil = 0;
    hal->mediaStepUs = 0;
    hal->mediaHeld = 0;
    for (unsigned i = 0; i < UM_UNITS; i++)
        hal->diskSeenAt[i] = hal->diskSectors[i] ? hal->timeUs + UG_BOOT_US + ugAttachUs(card, i) : 0;
}

/* When the task has something to do next; UINT64_MAX = not before a command or a medium arrives. */
static uint64_t ugMediaDue(const UltraGsCard *card)
{
    const ug_hal_state *hal = &card->hal;
    if (!card->modules.media_fitted)
        return UINT64_MAX;
    uint64_t due = UINT64_MAX;
    const um_player *p = &ug_media;
    if (hal->mediaHeld)
        due = hal->mediaBusyUntil;
    else if ((p->ask && !p->served) || p->forget || p->loading)
        due = hal->mediaBusyUntil;
    else if (p->playing || p->feeding)
        due = hal->mediaBusyUntil > hal->mediaIdleUntil ? hal->mediaBusyUntil : hal->mediaIdleUntil;
    for (unsigned i = 0; i < UM_UNITS; i++)
    {
        if (hal->diskSeenAt[i] && hal->diskSeenAt[i] < due)
            due = hal->diskSeenAt[i];
    }
    return due;
}

/* Core 1 time for the frames decoded in this step, in microseconds. */
static uint32_t ugDecodeCost(const um_player *p, uint32_t frames)
{
    uint64_t samples, permille; /* of the core while playing at 44.1 kHz */
    if (p->format == UM_FMT_FLAC)
    {
        samples = p->decoder->flac.block;
        permille = p->bits > 16 ? 230 : 150;
    }
    else
    {
        samples = p->decoder->mp3.frame_samples;
        permille = 165 + (p->bitrate / 1000u) * 14u / 100u;
    }
    return (uint32_t)(samples * frames * permille * 1000000u / (44100u * (uint64_t)UG_TASK_SHARE_PERMILLE));
}

static void ugMediaStep(UltraGsCard *card)
{
    ug_hal_state *hal = &card->hal;
    um_player *p = &ug_media;
    for (unsigned i = 0; i < UM_UNITS; i++)
    {
        if (hal->diskSeenAt[i] && hal->diskSeenAt[i] <= hal->timeUs)
        {
            hal->diskSeenAt[i] = 0;
            um_medium(i, i != UM_UNIT_SD, hal->diskSectors[i]);
            return;
        }
    }
    if (hal->mediaHeld)
    {
        hal->mediaHeld = 0;
        if (!p->forget)
            p->served = true;
        return;
    }
    const bool asked = p->ask && !p->served && !p->forget;
    const uint32_t frames = p->decode_frames, decodeUs = p->decode_us;
    hal->mediaStepUs = 0;
    const bool more = um_task_step();
    if (p->open && p->decode_frames > frames)
    {
        const uint32_t cost = ugDecodeCost(p, p->decode_frames - frames);
        p->decode_us += cost;
        if (p->decode_us - decodeUs > p->decode_max_us)
            p->decode_max_us = p->decode_us - decodeUs;
        hal->mediaStepUs += cost;
    }
    const uint32_t took = hal->mediaStepUs;
    hal->mediaStepUs = 0;
    hal->mediaBusyUntil = hal->timeUs + (took > ULTRAGS_DISPATCH_US ? took : ULTRAGS_DISPATCH_US);
    hal->mediaIdleUntil = more ? 0 : hal->timeUs + UG_MEDIA_IDLE_US;
    if (asked && p->served && took > ULTRAGS_DISPATCH_US)
    {
        p->served = false; /* the host gets its answer when the time is over */
        hal->mediaHeld = 1;
    }
}

bool UltraGsHasUnit(const UltraGsCard *card, unsigned unit) { return ugHasUnit(card, unit); }

void UltraGsSetDisk(UltraGsCard *card, uint64_t now, unsigned unit, const UltraGsDisk *disk, uint32_t sectors)
{
    if (!ugHasUnit(card, unit))
        return;
    if (!disk || !disk->read)
        sectors = 0;
    ug_modules *previous = ugEnter(card);
    if (sectors != card->hal.diskSectors[unit])
    {
        ugRun(card, now);
        um_medium(unit, unit != UM_UNIT_SD, 0); /* what was there is gone at once */
        card->hal.diskSectors[unit] = sectors;
        card->hal.diskSeenAt[unit] = sectors ? card->hal.timeUs + ugAttachUs(card, unit) : 0;
    }
    if (sectors)
        card->disk[unit] = *disk;
    else
        memset(&card->disk[unit], 0, sizeof(card->disk[unit]));
    ugLeave(previous);
}

void UltraGsGetMedia(const UltraGsCard *card, UltraGsMediaStatus *out)
{
    ug_modules *previous = ugEnter(card);
    memset(out, 0, sizeof(*out));
    out->fitted = card->modules.media_fitted;
    out->board = card->config.board;
    if (out->fitted)
        ug_storage_media_report(out);
    ugLeave(previous);
}
