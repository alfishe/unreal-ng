/* SPDX-License-Identifier: GPL-2.0-or-later
 * This program is free software under GPL version 2 or any later version.
 *
 * Buffered, seekable input of the media decoders, with an MSB-first bit reader.
 * The file (or the ring filled by the host) is behind two callbacks.
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>

enum {                             /* internal results; <0 ends the track */
    UM_OK=0, UM_EOF=1,
    UM_E_IO=-1,                    /* the medium does not read */
    UM_E_GONE=-2,                  /* the medium was removed */
    UM_E_FORMAT=-3,                /* damaged, or not this format */
    UM_E_UNSUPPORTED=-4,           /* good file, outside our limits */
    UM_E_MEMORY=-5,                /* PSRAM failure or not enough of it */
    UM_E_STOP=-6                   /* the player was told to stop */
};

#define UM_SOURCE_BYTES 2048u

typedef struct um_source {
    /* Bytes delivered, 0 at the end, or UM_E_*. */
    int (*read)(void *ctx,uint8_t *dst,uint32_t n);
    int (*seek)(void *ctx,uint32_t position);   /* NULL: a stream */
    void (*yield)(void *ctx);                   /* called at bounded intervals */
    void *ctx;
    uint32_t size;                 /* bytes, UINT32_MAX = not known */
    uint32_t base;                 /* file position of buffer[0] */
    uint32_t fill, at;
    int error;                     /* sticky UM_EOF / UM_E_* */
    /* bit reader: `have` valid bits at the top of `cache` */
    uint32_t cache; int have;
    uint16_t crc16;                /* of the bytes consumed since um_crc_start */
    uint32_t crc_from;
    uint8_t buffer[UM_SOURCE_BYTES] __attribute__((aligned(4)));
} um_source;

void um_source_init(um_source *s);
int um_source_seek(um_source *s,uint32_t position);
uint32_t um_source_tell(const um_source *s);    /* byte aligned positions only */
/* Whole bytes; 0 or the sticky error. The bit reader must be byte aligned. */
int um_source_bytes(um_source *s,uint8_t *dst,uint32_t n);
int um_source_skip(um_source *s,uint32_t n);

uint32_t um_bits_slow(um_source *s,unsigned n);
/* n = 0..25; past the end the result is 0 and s->error is set */
static inline uint32_t um_bits(um_source *s,unsigned n) {
    if(!n) return 0;
    if(s->have<(int)n) return um_bits_slow(s,n);
    uint32_t v=s->cache>>(32-n);
    s->cache<<=n; s->have-=(int)n;
    return v;
}
void um_bits_fill(um_source *s);
void um_bits_align(um_source *s);
void um_crc_start(um_source *s);
uint16_t um_crc_stop(um_source *s);             /* CRC-16/UMTS (FLAC frames) */
