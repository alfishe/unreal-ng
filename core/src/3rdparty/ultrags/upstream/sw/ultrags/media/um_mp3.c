/* SPDX-License-Identifier: GPL-2.0-or-later
 * This program is free software under GPL version 2 or any later version.
 *
 * Derived in part from libmad 0.15.1b, Copyright (C) 2000-2004 Underbit
 * Technologies, Inc., GPL-2.0-or-later: see mad/.
 */
#include "um_mp3.h"
#include <string.h>
#include <limits.h>
#define FPM_M0
#define OPT_SSO
#include "mad/um_mad.h"

static inline void um_mad_yield(struct um_mad *m) {
    um_source *s=((um_mp3 *)m->owner)->source;
    if(s->yield) s->yield(s->ctx);
}
#include "mad/bit.c"
#include "mad/huffman.c"
#include "mad/layer3.c"
#include "mad/synth.c"

typedef struct { uint32_t rate,bitrate,bytes,samples;uint8_t lsf,v25,mode,extension,crc,pad; } mp3_header;
static bool parse(const uint8_t b[4],mp3_header *h) {
    static const uint16_t rates[3]={44100,48000,32000};
    static const uint8_t kbit8[2][15]={{0,4,5,6,7,8,10,12,14,16,20,24,28,32,40},{0,1,2,3,4,5,6,7,8,10,12,14,16,18,20}};
    if(b[0]!=0xff || (b[1]&0xe0)!=0xe0 || (b[1]&6)!=2) return false;
    unsigned version=(b[1]>>3)&3,br=b[2]>>4,sr=(b[2]>>2)&3;
    if(version==1 || !br || br==15 || sr==3 || (b[3]&3)==2) return false;  /* free format: no */
    h->lsf=version!=3;h->v25=version==0;
    h->rate=(uint32_t)rates[sr]>>(h->v25?2:h->lsf?1:0);
    h->bitrate=kbit8[h->lsf][br]*8000u;h->pad=(b[2]>>1)&1;
    h->samples=h->lsf?576:1152;
    h->bytes=(h->lsf?72u:144u)*h->bitrate/h->rate+h->pad;
    h->crc=!(b[1]&1);h->mode=b[3]>>6;h->extension=(b[3]>>4)&3;
    return true;
}
bool um_mp3_header_ok(const uint8_t b[4]) { mp3_header h;return parse(b,&h); }
/* Version, layer and sampling rate stay the same through a file. */
#define SIGNATURE(b) ((((uint32_t)(b)[1]&0xfe)<<8)|((b)[2]&0x0c))

static int32_t clip16(int32_t v) {
    v=(v+(1<<12))>>13;
    return v>32767?32767:v<-32768?-32768:v;
}
static int granule_done(struct um_mad *mad) {
    um_mp3 *m=mad->owner;unsigned nch=m->nch;
    for(unsigned s=0;s<18;s++) {
        for(unsigned ch=0;ch<nch;ch++) synth_slot(mad->sbsample[ch][s],mad->f->filter[ch],m->phase,mad->f->slot[ch]);
        m->phase=(uint8_t)((m->phase+1)&15);
        for(unsigned i=0;i<32;i++)
            for(unsigned ch=0;ch<nch;ch++) m->pcm[i*nch+ch]=(int16_t)clip16(mad->f->slot[ch][i]);
        if(!m->warm) { int e=m->emit(m->ctx,m->pcm,32,(uint8_t)nch);if(e) return e; }
        if((s&3)==3) um_mad_yield(mad);
    }
    return 0;
}
/* Find a header like the file's own; `limit` bytes at most. b gets it, the
 * source stands behind it. */
static int find(um_mp3 *m,um_source *s,uint8_t b[4],mp3_header *h,uint32_t limit) {
    int e=um_source_bytes(s,b,4);if(e) return e;
    for(;;) {
        uint32_t at=um_source_tell(s);
        if(m->end && at>m->end) return UM_EOF;
        if(parse(b,h) && (!m->signature || SIGNATURE(b)==m->signature)) return 0;
        if(!limit--) return UM_E_FORMAT;
        memmove(b,b+1,3);
        if((e=um_source_bytes(s,b+3,1))) return e;
    }
}
static void reset(um_mp3 *m) {
    struct um_mad_filter *f=m->mad.f;
    memset(&m->mad,0,sizeof(m->mad));memset(f,0,sizeof(*f));m->mad.owner=m;m->mad.f=f;
    m->held=0;m->phase=0;
}
static uint32_t be32(const uint8_t *p) { return ((uint32_t)p[0]<<24)|((uint32_t)p[1]<<16)|((uint32_t)p[2]<<8)|p[3]; }
int um_mp3_open(um_mp3 *m,um_source *s) {
    int (*emit)(void *,const int16_t *,uint32_t,uint8_t)=m->emit;void *ctx=m->ctx;
    struct um_mad_filter *f=m->mad.f;
    memset(m,0,sizeof(*m));m->emit=emit;m->ctx=ctx;m->source=s;m->mad.f=f;
    if(s->size!=UINT32_MAX && s->seek) {
        /* An ID3v1 tag behind the last frame is not music. */
        m->end=s->size;
        uint32_t here=um_source_tell(s);uint8_t tag[3];
        if(s->size>here+128u) {
            int e=um_source_seek(s,s->size-128u);if(e) return e;
            if((e=um_source_bytes(s,tag,3))) return e<0?e:UM_E_FORMAT;
            if(!memcmp(tag,"TAG",3)) m->end-=128u;
            if((e=um_source_seek(s,here))) return e;
        }
    }
    uint8_t b[4];mp3_header h;
    for(unsigned tries=0;;tries++) {
        int e=find(m,s,b,&h,65536u);if(e) return e<0?e:UM_E_FORMAT;
        uint32_t at=um_source_tell(s)-4u;
        m->first_frame=at;m->signature=SIGNATURE(b);
        if(h.bytes<24u) return UM_E_FORMAT;
        /* The first frame may hold a Xing / Info / VBRI table. */
        uint8_t *d=m->reservoir;
        if((e=um_source_bytes(s,d,h.bytes-4u))) return e<0?e:UM_E_FORMAT;
        uint8_t next[4];mp3_header n;
        bool good=true;
        if(!um_source_bytes(s,next,4)) good=parse(next,&n) && SIGNATURE(next)==m->signature;
        if(!good && tries<32) {
            /* one accidental sync code: go on behind it */
            m->signature=0;
            if(!s->seek) continue;
            if((e=um_source_seek(s,at+1u))) return e;
            continue;
        }
        if(!good) return UM_E_FORMAT;
        m->rate=h.rate;m->nch=h.mode==3?1:2;m->frame_samples=h.samples;m->bitrate=m->average=h.bitrate;
        unsigned skip=(h.crc?2u:0u)+(h.lsf?(m->nch==1?9u:17u):(m->nch==1?17u:32u));
        const uint8_t *x=d+skip;uint32_t left=h.bytes-4u>skip?h.bytes-4u-skip:0,bytes=0;
        bool table=false;
        if(left>=8 && (!memcmp(x,"Xing",4) || !memcmp(x,"Info",4))) {
            table=true;m->vbr=x[0]=='X';uint32_t flags=be32(x+4),o=8;
            if((flags&1) && left>=o+4) { m->frames=be32(x+o);o+=4; }
            if((flags&2) && left>=o+4) { bytes=be32(x+o);o+=4; }
            if((flags&4) && left>=o+100) { memcpy(m->toc,x+o,100);m->has_toc=true;o+=100; }
            if(flags&8) o+=4;
            if(left>=o+24 && (!memcmp(x+o,"LAME",4) || !memcmp(x+o,"Lavc",4) || !memcmp(x+o,"Lavf",4))) {
                m->delay=((uint32_t)x[o+21]<<4)|(x[o+22]>>4);
                m->padding=((uint32_t)(x[o+22]&15)<<8)|x[o+23];
                if(m->delay>2880u) m->delay=0;
            }
        } else if(h.bytes>=36+26 && !memcmp(d+(h.crc?2:0)+32,"VBRI",4)) {
            const uint8_t *v=d+(h.crc?2:0)+32;
            table=true;m->vbr=true;bytes=be32(v+10);m->frames=be32(v+14);
        }
        uint32_t start=table?at+h.bytes:at;
        m->first_frame=start;
        if(m->end && !m->frames && m->end>start) m->frames=(m->end-start)/(h.bytes-h.pad+(h.rate==44100u || h.rate==22050u || h.rate==11025u?1u:0u));
        if(m->end && m->end>start) bytes=m->end-start;
        if(m->frames) {
            if(!table && m->end) {
                /* constant rate: exact in time, whatever the padding */
                m->total=(uint64_t)(m->end-start)*8u*m->rate/h.bitrate;
            } else m->total=(uint64_t)m->frames*h.samples;
            if(m->delay && m->total>m->delay+m->padding) m->total-=m->delay+m->padding;
            if(m->total && bytes) m->average=(uint32_t)((uint64_t)bytes*8u*m->rate/m->total);
        }
        if(m->average>320000u) m->average=320000u;
        reset(m);
        if(s->seek) return um_source_seek(s,start);
        /* A stream cannot go back: a frame without a table is lost (26 ms). */
        m->sample=table?0:h.samples;
        return 0;
    }
}
int um_mp3_frame(um_mp3 *m,um_source *s) {
    uint8_t b[4];mp3_header h;
    for(;;) {
        int e=find(m,s,b,&h,65536u);if(e) return e;
        if(h.bytes>UM_MP3_FRAME_MAX || (h.mode==3?1:2)!=m->nch) { ++m->bad_frames;continue; }
        if(m->end && um_source_tell(s)-4u+h.bytes>m->end) return UM_EOF;
        uint8_t side[34];unsigned si_len=h.lsf?(m->nch==1?9u:17u):(m->nch==1?17u:32u);
        if(h.bytes<4u+si_len+(h.crc?2u:0u)) { ++m->bad_frames;continue; }
        if(h.crc && (e=um_source_bytes(s,side,2))) return e;
        if((e=um_source_bytes(s,side,si_len))) return e;
        uint32_t main_bytes=h.bytes-4u-si_len-(h.crc?2u:0u);
        /* The reservoir keeps the last 511 bytes of main data. */
        if(m->held>UM_MP3_RESERVOIR) {
            memmove(m->reservoir,m->reservoir+m->held-UM_MP3_RESERVOIR,UM_MP3_RESERVOIR);
            m->held=UM_MP3_RESERVOIR;
        }
        if((e=um_source_bytes(s,m->reservoir+m->held,main_bytes))) return e;
        memset(m->reservoir+m->held+main_bytes,0,UM_MP3_GUARD);
        struct mad_bitptr ptr;struct sideinfo si;unsigned data_bits,private_bits;
        mad_bit_init(&ptr,side);
        enum mad_error error=III_sideinfo(&ptr,m->nch,h.lsf,&si,&data_bits,&private_bits);
        uint32_t held=m->held;m->held+=main_bytes;m->bitrate=h.bitrate;
        m->sample+=h.samples;
        if(si.main_data_begin>held) {
            /* Behind a seek or a gap its beginning is missing: silence. */
            goto silent;
        }
        if(error || data_bits>(si.main_data_begin+main_bytes)*8u) { ++m->bad_frames;goto silent; }
        mad_bit_init(&ptr,m->reservoir+held-si.main_data_begin);
        {
            unsigned sfreq=h.rate*(h.v25?2u:1u);
            unsigned sfreqi=((sfreq>>7)&15u)+((sfreq>>15)&1u)-8u+(h.v25?3u:0u);
            e=III_decode(&m->mad,&ptr,&si,m->nch,h.lsf,sfreqi,h.extension,h.mode==1,granule_done);
        }
        if(e==UM_E_FORMAT) { ++m->bad_frames;e=0; }
        if(m->warm) --m->warm;
        return e;
    silent:
        if(m->warm) { --m->warm;return 0; }
        memset(m->pcm,0,sizeof(m->pcm));
        for(uint32_t i=0;i<h.samples;i+=32) if((e=m->emit(m->ctx,m->pcm,32,m->nch))) return e;
        return 0;
    }
}
int um_mp3_seek(um_mp3 *m,um_source *s,uint64_t target) {
    if(!s->seek) return UM_E_UNSUPPORTED;
    uint64_t total=m->total?m->total:1;
    if(target>=total) target=total-1;
    uint32_t bytes=m->end>m->first_frame?m->end-m->first_frame:0,at=0;
    uint64_t frame=(target+m->delay)/m->frame_samples;
    if(m->has_toc) {
        /* 100 points, straight lines between them */
        uint32_t scaled=(uint32_t)(target*25600u/total),i=scaled>>8,part=scaled&255;
        uint32_t a=m->toc[i],c=i<99?m->toc[i+1]:256;
        if(c<a) c=a;
        at=(uint32_t)(((uint64_t)bytes*((a<<8)+(c-a)*part))>>16);
    } else at=(uint32_t)((uint64_t)bytes*target/total);
    /* Three frames earlier: they fill the reservoir and the filters. */
    uint32_t back=3u*(uint32_t)((uint64_t)bytes*m->frame_samples/total);
    uint8_t warm=3;
    if(at<=back || frame<3) { at=0;frame=0;warm=0; }
    else { at-=back;frame-=3; }
    reset(m);m->warm=warm;
    m->sample=frame*m->frame_samples;
    return um_source_seek(s,m->first_frame+at);
}
