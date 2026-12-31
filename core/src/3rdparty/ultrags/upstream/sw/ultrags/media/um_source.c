/* SPDX-License-Identifier: GPL-2.0-or-later
 * This program is free software under GPL version 2 or any later version.
 */
#include "um_source.h"
#include <string.h>
static const uint16_t crc16_nibble[16]={
    0x0000,0x8005,0x800f,0x000a,0x801b,0x001e,0x0014,0x8011,
    0x8033,0x0036,0x003c,0x8039,0x0028,0x802d,0x8027,0x0022
};
static void crc_take(um_source *s,uint32_t upto) {
    uint32_t c=s->crc16;
    for(uint32_t i=s->crc_from;i<upto;i++) {
        c=((c<<4)^crc16_nibble[((c>>12)^(s->buffer[i]>>4))&15])&0xffff;
        c=((c<<4)^crc16_nibble[((c>>12)^s->buffer[i])&15])&0xffff;
    }
    s->crc16=(uint16_t)c;s->crc_from=upto;
}
/* Bytes the bit cache still holds are counted as not consumed. */
static uint32_t consumed(const um_source *s) { return s->at-(uint32_t)s->have/8u; }
/* Keep `keep` bytes in front of `at` (they may be in the cache) and read on. */
static void refill(um_source *s) {
    if(s->error) return;
    uint32_t from=consumed(s);
    crc_take(s,from);
    uint32_t left=s->fill-from;
    memmove(s->buffer,s->buffer+from,left);
    s->base+=from;s->at-=from;s->crc_from=0;s->fill=left;
    if(s->yield) s->yield(s->ctx);
    int got=s->read(s->ctx,s->buffer+left,UM_SOURCE_BYTES-left);
    if(got<0) s->error=got;
    else if(!got) s->error=UM_EOF;
    else s->fill+=(uint32_t)got;
}
void um_source_init(um_source *s) {
    s->base=s->fill=s->at=0;s->error=0;s->cache=0;s->have=0;s->crc16=0;s->crc_from=0;
}
uint32_t um_source_tell(const um_source *s) { return s->base+consumed(s); }
int um_source_seek(um_source *s,uint32_t position) {
    if(!s->seek) return UM_E_UNSUPPORTED;
    int e=s->seek(s->ctx,position);
    um_source_init(s);s->base=position;
    if(e) s->error=e;
    return e;
}
int um_source_bytes(um_source *s,uint8_t *dst,uint32_t n) {
    while(n && s->have>=8) { *dst++=(uint8_t)um_bits(s,8);--n; }
    while(n) {
        if(s->at==s->fill) { refill(s);if(s->at==s->fill) return s->error; }
        uint32_t k=s->fill-s->at;if(k>n)k=n;
        memcpy(dst,s->buffer+s->at,k);dst+=k;s->at+=k;n-=k;
    }
    return 0;
}
int um_source_skip(um_source *s,uint32_t n) {
    uint32_t to=um_source_tell(s)+n;
    if(n>UM_SOURCE_BYTES && s->seek) return um_source_seek(s,to);
    while(n && s->have>=8) { (void)um_bits(s,8);--n; }
    while(n) {
        if(s->at==s->fill) { refill(s);if(s->at==s->fill) return s->error; }
        uint32_t k=s->fill-s->at;if(k>n)k=n;
        s->at+=k;n-=k;
    }
    return 0;
}
void um_bits_fill(um_source *s) {
    while(s->have<=24) {
        if(s->at==s->fill) { refill(s);if(s->at==s->fill) return; }
        s->cache|=(uint32_t)s->buffer[s->at++]<<(24-s->have);s->have+=8;
    }
}
uint32_t um_bits_slow(um_source *s,unsigned n) {
    um_bits_fill(s);
    if(s->have<(int)n) { s->cache=0;s->have=0;return 0; }
    uint32_t v=s->cache>>(32-n);
    s->cache<<=n;s->have-=(int)n;return v;
}
void um_bits_align(um_source *s) {
    int drop=s->have&7;
    s->cache<<=drop;s->have-=drop;
}
void um_crc_start(um_source *s) { s->crc16=0;s->crc_from=consumed(s); }
uint16_t um_crc_stop(um_source *s) { crc_take(s,consumed(s));return s->crc16; }
