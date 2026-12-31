/* SPDX-License-Identifier: GPL-2.0-or-later
 * This program is free software under GPL version 2 or any later version.
 *
 * MPEG audio Layer III (MPEG 1, 2 and 2.5, mono and stereo) for the Ultra GS
 * media player: stream handling is ours, the transform is libmad's.
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "um_source.h"

#define UM_MP3_RESERVOIR 511u
#define UM_MP3_FRAME_MAX 1441u      /* 320 kbit/s at 32 kHz, padded */
#define UM_MP3_GUARD 16u

/* Working arrays of the transform; nothing survives a frame but these. */
struct um_mad_filter {              /* apart: um_mp3 must fit 16 KiB of XIP RAM */
    int32_t filter[2][2][2][16][8];
    int32_t output[36];
    int32_t slot[2][32];
};
struct um_mad {
    int32_t xr[2][576];
    int32_t sbsample[2][18][32];
    int32_t overlap[2][32][18];
    struct um_mad_filter *f;
    void *owner;
};

typedef struct {
    struct um_mad mad;
    uint8_t reservoir[UM_MP3_RESERVOIR+UM_MP3_FRAME_MAX+UM_MP3_GUARD];
    int16_t pcm[64];
    uint32_t held;                  /* bytes of old main data in reservoir */
    uint8_t phase, nch;
    uint8_t warm;                   /* frames to decode silently after a seek */
    /* the stream */
    uint32_t rate, first_frame, end, frames, frame_samples;
    uint64_t total;                 /* output samples, 0 = not known */
    uint64_t sample;                /* number of the next frame's first sample */
    uint32_t bitrate;               /* bit/s of the last frame */
    uint32_t average;               /* bit/s over the file */
    uint32_t delay, padding;        /* encoder delay / padding (LAME) */
    uint32_t signature;             /* fixed bits of the header */
    uint32_t bad_frames;
    uint8_t toc[100]; bool has_toc, vbr;
    int (*emit)(void *ctx,const int16_t *pcm,uint32_t frames,uint8_t channels);
    void *ctx;
    um_source *source;
} um_mp3;

/* The source stands behind an ID3v2 tag, or at the start of the file. m->emit,
 * m->ctx and m->mad.f are set by the caller. */
int um_mp3_open(um_mp3 *m,um_source *s);
/* One frame. 0, UM_EOF or UM_E_*; damaged frames are skipped. */
int um_mp3_frame(um_mp3 *m,um_source *s);
/* Approximate for VBR files without a table of contents. */
int um_mp3_seek(um_mp3 *m,um_source *s,uint64_t target);
/* True when the four bytes can start a Layer III frame. */
bool um_mp3_header_ok(const uint8_t b[4]);
