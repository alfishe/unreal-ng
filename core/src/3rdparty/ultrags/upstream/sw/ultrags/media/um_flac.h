/* SPDX-License-Identifier: GPL-2.0-or-later
 * This program is free software under GPL version 2 or any later version.
 *
 * FLAC decoder for the Ultra GS media player. Written for this card from the
 * format description (RFC 9639); no code of another decoder is used.
 *
 * A frame is never held in SRAM: channel 0 is parked in the PSRAM scratch area
 * in slices, channel 1 is decoded slice by slice, joined with it and emitted.
 * Any block size of the format (up to 65535 samples) therefore fits.
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "um_source.h"

#define UM_FLAC_SLICE 64u          /* samples: one 256-byte PSRAM transaction */
#define UM_FLAC_MAX_ORDER 32u
#define UM_FLAC_SCRATCH(block) ((uint32_t)(block)*4u)

typedef struct {
    /* STREAMINFO */
    uint32_t rate, max_block;
    uint64_t total;                /* frames, 0 = not known */
    uint8_t channels, bits;
    uint32_t first_frame;          /* file offset of the first audio frame */
    /* the frame being decoded */
    uint64_t sample;               /* number of its first sample */
    uint32_t block,frame_at;       /* its length; file offset of its header */
    uint8_t mode, frame_bits, blocking;
    uint32_t bad_frames;
    /* prediction */
    int32_t history[UM_FLAC_MAX_ORDER+UM_FLAC_SLICE];
    int32_t coef[UM_FLAC_MAX_ORDER];
    int32_t other[UM_FLAC_SLICE];
    int16_t pcm[UM_FLAC_SLICE*2];
} um_flac;

/* PSRAM scratch and PCM output of the decoder. Both return 0 or a UM_E_*. */
typedef struct {
    int (*park)(void *ctx,uint32_t offset,const void *src,uint32_t n);
    int (*fetch)(void *ctx,uint32_t offset,void *dst,uint32_t n);
    int (*emit)(void *ctx,const int16_t *pcm,uint32_t frames,uint8_t channels);
    void *ctx;
} um_flac_io;

/* The source stands at "fLaC". */
int um_flac_open(um_flac *f,um_source *s);
/* Decode one frame. 0 = done, UM_EOF at the end, UM_E_* on failure. A damaged
 * frame is skipped (bad_frames counts it) and the next good one is decoded. */
int um_flac_frame(um_flac *f,um_source *s,const um_flac_io *io);
/* Place the source at the frame that holds `target`; f->sample is its start. */
int um_flac_seek(um_flac *f,um_source *s,uint64_t target);
