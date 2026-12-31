/* SPDX-License-Identifier: GPL-2.0-or-later
 * This program is free software under GPL version 2 or any later version.
 *
 * Media player of the Ultra GS card: volumes (USB sticks and card readers, an
 * SD card on the SPI bus), folders, MP3 / FLAC tracks, loading of modules.
 *
 * All of it runs as one task on core 1 (um_task_step), beside the main loop
 * that renders audio and answers commands. The task gives way in um_yield();
 * on the card that switches back to the main loop (um_fiber.c), in tests and
 * in emulators it may do nothing. Commands never touch the decoder: they post
 * a request and stay pending until the task has served it.
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "um_source.h"
#include "um_flac.h"
#include "um_mp3.h"
#include "ff.h"

#define UM_UNITS 5u                 /* 0..3 USB logical units, 4 = SD on SPI */
#define UM_UNIT_SD 4u
#define UM_PATH_MAX 255u
#define UM_TEXT_MAX 64u             /* title / artist / album, CP866 */

enum { UM_FMT_NONE,UM_FMT_MP3,UM_FMT_FLAC };
enum { UM_UNIT_EMPTY,UM_UNIT_PRESENT,UM_UNIT_MOUNTED,UM_UNIT_BAD };
/* MEDIA_STATE.state */
enum { UM_S_IDLE,UM_S_READY,UM_S_PLAYING,UM_S_PAUSED,UM_S_ENDED,UM_S_FAILED,UM_S_BUFFERING };
/* MEDIA_STATE.reason: why the last request or the track failed */
enum {
    UM_R_NONE,UM_R_NO_MEDIUM,UM_R_REMOVED,UM_R_READ,UM_R_NO_FILESYSTEM,UM_R_NOT_FOUND,
    UM_R_NOT_A_TRACK,UM_R_DAMAGED,UM_R_UNSUPPORTED,UM_R_NO_MEMORY,UM_R_STOPPED,UM_R_BUSY
};
/* requests: posted by a command, served by the task */
enum { UM_Q_NONE,UM_Q_VOLUME,UM_Q_DIR,UM_Q_OPEN,UM_Q_START,UM_Q_SEEK,UM_Q_LOAD,UM_Q_CLOSE };

typedef struct {
    uint8_t state,usb;              /* UM_UNIT_*; 1 = USB */
    uint8_t fs;                     /* FS_FAT12.. FS_EXFAT once mounted */
    uint16_t change;                /* grows with every insertion / removal */
    uint32_t sectors;               /* 512-byte sectors */
} um_unit;

typedef struct {
    uint32_t size;uint16_t date,time;uint8_t attr;
    char name[FF_LFN_BUF+1],alt[13];
} um_entry;

typedef union { um_flac flac;um_mp3 mp3; } um_decoder;

typedef struct {
    um_unit unit[UM_UNITS];
    /* request */
    uint8_t ask,ask_unit,ask_kind;  /* UM_Q_*, volume, object kind */
    uint32_t ask_value;
    uint8_t reason,ask_status;      /* UM_R_*, wire status of the request */
    bool served;                    /* the task has finished `ask` */
    bool forget;                    /* the command was cancelled meanwhile */
    char path[UM_PATH_MAX+1];
    /* MEDIA_DIR */
    DIR dir;um_entry entry;
    char dir_path[UM_PATH_MAX+1];uint8_t dir_unit;uint16_t dir_index,dir_change;bool dir_open;
    uint8_t reply[128];uint8_t reply_length;
    char label[12];uint32_t serial;
    /* the open track */
    FATFS fs[2];                    /* 0 = track, 1 = everything else */
    uint8_t fs_unit[2];uint16_t fs_change[2];
    FIL file,load;
    um_source source;
    um_decoder *decoder;struct um_mad_filter filter;
    uint8_t format,track_unit;bool open,playing,ended,failed,from_host,feeding;
    uint16_t track_change;
    uint32_t rate;uint8_t channels,bits;
    uint32_t file_size,bitrate;
    uint64_t total;                 /* sample frames, 0 = not known */
    uint64_t base;                  /* track position of stream position 0 */
    uint32_t skip;                  /* frames to drop: seek, encoder delay */
    uint64_t left;                  /* frames still to deliver */
    char text[3][UM_TEXT_MAX];
    /* MEDIA_LOAD */
    uint16_t load_handle;uint32_t load_at,load_size;bool loading;
    /* measurements (MEDIA_STATS) */
    uint32_t decode_us,decode_max_us,decode_frames,read_bytes,read_us,read_max_us,retries;
    bool in_task,abort;
    uint8_t copy[512] __attribute__((aligned(4)));
} um_player;

#include "ug_media_state.h" /* ug_media is per card */

/* --- called by the card --- */
void um_player_init(void *decoder_memory);
/* One unit of work: serve a request, load a block, or decode a frame.
 * Returns true when there may be more to do at once. */
bool um_task_step(void);
/* A medium appeared (sectors != 0) or went away. Any context on core 1. */
void um_medium(unsigned unit,bool usb,uint32_t sectors);
int um_reason(int error);
void ug_storage_media_reset(void);  /* before the decoder memory is lost */

/* --- provided by the board (um_usb.c, um_sd.c) or a test --- */
int um_disk_read(unsigned unit,uint32_t lba,uint8_t *dst,unsigned count); /* UM_OK / UM_E_* */
void um_disk_poll(void);            /* hot plug, USB events; from the task */
bool um_yield(void);                /* false: time does not pass here (no main loop) */
uint32_t um_time_us(void);
void um_disk_stats(uint32_t out[5]); /* slice_max_us .. reserved of MEDIA_STATS */
uint8_t um_disk_ports(void);        /* bit0 USB, bit1 SD */

/* --- provided by the storage engine (ug_media.inc) --- */
/* PCM ring + scratch area in one PSRAM object. 0 or a wire error. */
uint8_t um_pcm_open(uint32_t rate,uint8_t channels,uint32_t ring,uint32_t scratch);
bool um_pcm_owned(void);            /* the object is still ours */
void um_pcm_close(void);
bool um_pcm_flush(void);            /* drop what is queued; false: the track has ended */
void um_pcm_eof(void);
uint32_t um_pcm_free(void);         /* bytes */
uint64_t um_pcm_position(void);     /* frames that have been heard */
int um_pcm_write(const int16_t *pcm,uint32_t bytes);
int um_scratch_write(uint32_t offset,const void *src,uint32_t n);
int um_scratch_read(uint32_t offset,void *dst,uint32_t n);
uint8_t um_pcm_start(void);         /* becomes the foreground instance */
uint8_t um_object_create(uint8_t kind,uint32_t size,uint16_t *handle);
int um_object_write(uint16_t handle,uint32_t offset,const uint8_t *src,uint32_t n);
void um_object_done(uint16_t handle,bool ok);
/* compressed bytes fed by the host: delivered, 0 at the end, UM_E_* */
int um_feed_read(uint8_t *dst,uint32_t n);
bool um_feed_ready(void);           /* enough for any frame, or the last bytes */
