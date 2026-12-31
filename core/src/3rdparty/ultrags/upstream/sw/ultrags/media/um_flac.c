/* SPDX-License-Identifier: GPL-2.0-or-later
 * This program is free software under GPL version 2 or any later version.
 */
#include "um_flac.h"
#include <string.h>
enum { INDEPENDENT,LEFT_SIDE,SIDE_RIGHT,MID_SIDE };
static const uint8_t leading[256]={
    8,7,6,6,5,5,5,5,4,4,4,4,4,4,4,4,3,3,3,3,3,3,3,3,3,3,3,3,3,3,3,3,
    2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,
    1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,
    1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1
};
static uint8_t crc8(uint8_t c,uint8_t v) {
    c^=v;
    for(unsigned i=0;i<8;i++) c=(uint8_t)((c<<1)^((c&128)?7:0));
    return c;
}
static uint32_t bits32(um_source *s,unsigned n) {
    if(n<=16) return um_bits(s,n);
    uint32_t high=um_bits(s,n-16);
    return (high<<16)|um_bits(s,16);
}
static int32_t signed_bits(um_source *s,unsigned n) {
    if(!n) return 0;
    uint32_t v=bits32(s,n);
    return n==32?(int32_t)v:(int32_t)(v<<(32-n))>>(32-n);
}
int um_flac_open(um_flac *f,um_source *s) {
    uint8_t b[38];
    memset(f,0,sizeof(*f));
    int e=um_source_bytes(s,b,4);if(e) return e<0?e:UM_E_FORMAT;
    if(memcmp(b,"fLaC",4)) return UM_E_FORMAT;
    bool last=false,first=true;
    while(!last) {
        if((e=um_source_bytes(s,b,4))) return e<0?e:UM_E_FORMAT;
        last=b[0]>>7;uint32_t n=((uint32_t)b[1]<<16)|((uint32_t)b[2]<<8)|b[3];
        if((b[0]&127)==127) return UM_E_FORMAT;
        if(first) {
            if((b[0]&127) || n<34) return UM_E_FORMAT;
            if((e=um_source_bytes(s,b,34))) return e<0?e:UM_E_FORMAT;
            n-=34;first=false;
            f->max_block=((uint32_t)b[2]<<8)|b[3];
            f->rate=((uint32_t)b[10]<<12)|((uint32_t)b[11]<<4)|(b[12]>>4);
            f->channels=(uint8_t)(((b[12]>>1)&7)+1);
            f->bits=(uint8_t)((((b[12]&1)<<4)|(b[13]>>4))+1);
            f->total=((uint64_t)(b[13]&15)<<32)|((uint32_t)b[14]<<24)|((uint32_t)b[15]<<16)|((uint32_t)b[16]<<8)|b[17];
        }
        if(n && (e=um_source_skip(s,n))) return e<0?e:UM_E_FORMAT;
    }
    f->first_frame=um_source_tell(s);
    if(!f->rate || f->max_block<16) return UM_E_FORMAT;
    if(f->channels>2 || f->bits>24 || f->bits<8 || f->rate<8000 || f->rate>48000) return UM_E_UNSUPPORTED;
    return 0;
}
/* A frame header behind its 15-bit sync code. 0: found, 1: not one. */
static int header(um_flac *f,um_source *s) {
    uint8_t c=crc8(crc8(0,0xff),(uint8_t)(0xf8|f->blocking)),b;
#define NEXT(v) do { (v)=(uint8_t)um_bits(s,8);c=crc8(c,(v)); } while(0)
    NEXT(b);unsigned block_code=b>>4,rate_code=b&15;
    NEXT(b);unsigned layout=b>>4,depth=(b>>1)&7;
    if(!block_code || rate_code==15 || layout>10 || depth==3 || (b&1)) return 1;
    static const uint8_t depths[8]={0,8,12,0,16,20,24,32};
    NEXT(b);
    uint64_t number;unsigned more=0;
    if(b<128) number=b;
    else {
        while(more<7 && (b&(128u>>more))) more++;
        if(more<2 || more>7) return 1;
        number=b&(127u>>more);
        while(--more) { NEXT(b);if((b&0xc0)!=0x80) return 1;number=(number<<6)|(b&63); }
    }
    uint32_t block;
    if(block_code==1) block=192;
    else if(block_code<6) block=576u<<(block_code-2);
    else if(block_code<8) { NEXT(b);block=b;if(block_code==7) { NEXT(b);block=(block<<8)|b; }++block; }
    else block=256u<<(block_code-8);
    static const uint32_t rates[12]={0,88200,176400,192000,8000,16000,22050,24000,32000,44100,48000,96000};
    uint32_t rate=f->rate;
    if(rate_code && rate_code<12) rate=rates[rate_code];
    else if(rate_code>=12) {
        NEXT(b);rate=b;if(rate_code>12) { NEXT(b);rate=(rate<<8)|b; }
        rate*=rate_code==12?1000u:rate_code==14?10u:1u;
    }
    uint8_t want=c;b=(uint8_t)um_bits(s,8);
#undef NEXT
    if(b!=want) return 1;
    unsigned channels=layout<8?layout+1:2;
    if(rate!=f->rate || channels!=f->channels || (depth && depths[depth]!=f->bits) || block>65535u ||
       (f->max_block && block>f->max_block)) return 1;
    f->mode=layout<8?INDEPENDENT:(uint8_t)(layout-7);
    f->frame_bits=f->bits;f->block=block;
    f->sample=f->blocking?number:number*f->max_block;
    return 0;
}
/* Look for the next frame header from the current position. */
static int sync(um_flac *f,um_source *s,uint32_t limit) {
    um_bits_align(s);
    uint32_t start=um_source_tell(s);
    for(;;) {
        um_bits_fill(s);
        if(s->have<16) return s->error?s->error:UM_E_FORMAT;
        if((s->cache>>17)!=0x7ffcu) {
            s->cache<<=8;s->have-=8;
            if(um_source_tell(s)-start>limit) return UM_E_FORMAT;
            continue;
        }
        uint32_t at=um_source_tell(s);
        um_crc_start(s);
        f->blocking=(uint8_t)(um_bits(s,16)&1);
        int r=header(f,s);
        if(s->error<0) return s->error;
        if(!r) { f->frame_at=at;return 0; }
    }
}
static int residual_run(um_source *s,int32_t *dst,uint32_t n,unsigned k) {
    while(n) {
        if(s->fill-s->at<12u) {
            /* near the end of the buffer: one symbol at a time, all checks */
            um_bits_fill(s);
            uint32_t q=0;
            while(!s->cache) {
                if(!s->have) return s->error<0?s->error:UM_E_FORMAT;
                q+=(uint32_t)s->have;s->have=0;um_bits_fill(s);
                if(q>(1u<<24)) return UM_E_FORMAT;
            }
            unsigned z=0;while(!(s->cache&0x80000000u)) { s->cache<<=1;++z; }
            if(s->have<(int)(z+1)) return s->error<0?s->error:UM_E_FORMAT;
            s->cache<<=1;s->have-=(int)z+1;q+=z;
            uint32_t v=(q<<k)|bits32(s,k);
            *dst++=(int32_t)((v>>1)^(0u-(v&1)));--n;
            continue;
        }
        uint32_t cache=s->cache;int have=s->have;
        const uint8_t *p=s->buffer+s->at,*end=s->buffer+s->fill-12u;
        do {
            while(have<=24) { cache|=(uint32_t)*p++<<(24-have);have+=8; }
            uint32_t q=leading[cache>>24];
            if(q==8) {
                q+=leading[(cache>>16)&255];
                if(q==16) {
                    q=0;
                    while(!(cache>>24)) {
                        cache<<=8;have-=8;q+=8;
                        while(have<=24) {
                            if(p>=end+8) { s->cache=cache;s->have=have;s->at=(uint32_t)(p-s->buffer);
                                um_bits_fill(s);cache=s->cache;have=s->have;p=s->buffer+s->at;
                                end=s->fill>=12u?s->buffer+s->fill-12u:s->buffer;
                                if(s->error && !cache) return s->error<0?s->error:UM_E_FORMAT;
                                break; }
                            cache|=(uint32_t)*p++<<(24-have);have+=8;
                        }
                        if(q>(1u<<24)) return UM_E_FORMAT;
                    }
                    unsigned z=leading[cache>>24];
                    cache<<=z+1;have-=(int)z+1;q+=z;goto low;
                }
            }
            cache<<=q+1;have-=(int)q+1;
        low:;
            uint32_t v=q;
            if(k<=16) {
                if(have<(int)k) while(have<=24) { cache|=(uint32_t)*p++<<(24-have);have+=8; }
                v=(v<<k)|((cache>>1)>>(31-k));cache<<=k;have-=(int)k;
            } else {
                s->cache=cache;s->have=have;s->at=(uint32_t)(p-s->buffer);
                v=(v<<k)|bits32(s,k);
                cache=s->cache;have=s->have;p=s->buffer+s->at;
                end=s->fill>=12u?s->buffer+s->fill-12u:s->buffer;
            }
            *dst++=(int32_t)((v>>1)^(0u-(v&1)));
        } while(--n && p<end);
        s->cache=cache;s->have=have;s->at=(uint32_t)(p-s->buffer);
    }
    return 0;
}
static void predict32(int32_t *x,uint32_t n,const int32_t *c,unsigned order,unsigned shift) {
    for(;n;--n,++x) {
        int32_t sum=0;const int32_t *h=x;const int32_t *q=c;
        unsigned k=order;
        while(k>=4) {
            sum+=q[0]*h[-1]+q[1]*h[-2]+q[2]*h[-3]+q[3]*h[-4];
            q+=4;h-=4;k-=4;
        }
        while(k) { sum+=*q++**--h;--k; }
        *x=(int32_t)((uint32_t)*x+(uint32_t)(sum>>shift));
    }
}
/* 64-bit sums from single-cycle 32-bit products: the sample is split at bit 12.
 * Valid while the coefficients add up to less than 2^19 (order 32 at 15 bits
 * reaches that only with every one at its negative limit: refused there). */
static void predict64(int32_t *x,uint32_t n,const int32_t *c,unsigned order,unsigned shift) {
    for(;n;--n,++x) {
        int32_t high=0,low=0;const int32_t *h=x,*q=c;
        for(unsigned k=order;k;--k) {
            int32_t v=*--h,w=*q++;
            high+=w*(v>>12);low+=w*(v&4095);
        }
        *x=(int32_t)((uint32_t)*x+(uint32_t)((((int64_t)high*4096)+low)>>shift));
    }
}
typedef struct {
    um_flac *f;const um_flac_io *io;unsigned channel,shift;
} um_flac_out;
static int32_t to16(int32_t v,unsigned bits) {
    if(bits==16) return v;
    if(bits<16) return (int32_t)((uint32_t)v<<(16-bits));
    unsigned drop=bits-16;                      /* rounded, without wrapping */
    v=(v>>drop)+((v>>(drop-1))&1);
    return v>32767?32767:v;
}
static int slice_out(um_flac_out *o,uint32_t at,int32_t *x,uint32_t n) {
    um_flac *f=o->f;
    if(o->shift) for(uint32_t i=0;i<n;i++) x[i]=(int32_t)((uint32_t)x[i]<<o->shift);
    if(f->channels==1) {
        for(uint32_t i=0;i<n;i++) f->pcm[i]=(int16_t)to16(x[i],f->bits);
        return o->io->emit(o->io->ctx,f->pcm,n,1);
    }
    if(!o->channel) return o->io->park(o->io->ctx,at*4u,x,n*4u);
    int e=o->io->fetch(o->io->ctx,at*4u,f->other,n*4u);if(e) return e;
    const int32_t *a=f->other;unsigned bits=f->bits;int16_t *d=f->pcm;
    for(uint32_t i=0;i<n;i++) {
        int32_t l=a[i],r=x[i];
        if(f->mode==LEFT_SIDE) r=l-r;
        else if(f->mode==SIDE_RIGHT) l=l+r;
        else if(f->mode==MID_SIDE) {
            int32_t side=r,mid=(int32_t)((uint32_t)l<<1)|(side&1);
            l=(mid+side)>>1;r=(mid-side)>>1;
        }
        d[2*i]=(int16_t)to16(l,bits);d[2*i+1]=(int16_t)to16(r,bits);
    }
    return o->io->emit(o->io->ctx,f->pcm,n,2);
}
static int subframe(um_flac *f,um_source *s,const um_flac_io *io,unsigned channel) {
    unsigned bits=f->frame_bits;
    if((f->mode==LEFT_SIDE || f->mode==MID_SIDE)?channel==1:f->mode==SIDE_RIGHT && channel==0) ++bits;
    if(um_bits(s,1)) return UM_E_FORMAT;
    unsigned type=um_bits(s,6);
    um_flac_out out={.f=f,.io=io,.channel=channel,.shift=0};
    if(um_bits(s,1)) {
        out.shift=1;
        while(!um_bits(s,1)) if(++out.shift>=bits || s->error<0) return s->error<0?s->error:UM_E_FORMAT;
        if(out.shift>=bits) return UM_E_FORMAT;
        bits-=out.shift;
    }
    int32_t *x=f->history+UM_FLAC_MAX_ORDER;
    int e;uint32_t block=f->block;
    if(type<2) {
        int32_t value=type?0:signed_bits(s,bits);
        for(uint32_t at=0;at<block;) {
            uint32_t n=block-at;if(n>UM_FLAC_SLICE)n=UM_FLAC_SLICE;
            for(uint32_t i=0;i<n;i++) x[i]=type?signed_bits(s,bits):value;
            if(s->error<0) return s->error;
            if((e=slice_out(&out,at,x,n))) return e;
            at+=n;if(s->yield) s->yield(s->ctx);
        }
        return 0;
    }
    unsigned order,shift=0;bool wide=false;
    static const int8_t fixed[5][4]={{0},{1},{2,-1},{3,-3,1},{4,-6,4,-1}};
    if(type>=8 && type<=12) {
        order=type-8;for(unsigned i=0;i<order;i++) f->coef[i]=fixed[order][i];
    } else if(type>=32) order=type-31;
    else return UM_E_FORMAT;
    if(order>block) return UM_E_FORMAT;
    /* Warm-up samples go to the output like any others: they open slice 0. */
    for(unsigned i=0;i<order;i++) x[i]=signed_bits(s,bits);
    if(type>=32) {
        unsigned precision=um_bits(s,4)+1;if(precision==16) return UM_E_FORMAT;
        int sh=signed_bits(s,5);if(sh<0) return UM_E_FORMAT;
        shift=(unsigned)sh;
        uint32_t sum=0;
        for(unsigned i=0;i<order;i++) { int32_t c=signed_bits(s,precision);f->coef[i]=c;sum+=(uint32_t)(c<0?-c:c); }
        if(sum>=1u<<19) return UM_E_FORMAT;
        /* The largest possible sum decides, not a rule of thumb. */
        wide=((uint64_t)sum<<(bits-1))>INT32_MAX;
    } else wide=bits>27;
    unsigned method=um_bits(s,2);if(method>1) return UM_E_FORMAT;
    unsigned wide_param=method?5:4,escape=method?31:15;
    unsigned porder=um_bits(s,4);uint32_t part=block>>porder;
    if((part<<porder)!=block || part<order || (porder && !part)) return UM_E_FORMAT;
    uint32_t at=0,in_slice=order,left=part-order;unsigned k=0,raw=0;bool escaped=false;
    uint32_t parts=1u<<porder;
#define PARAM() do { k=um_bits(s,wide_param);escaped=k==escape;if(escaped) raw=um_bits(s,5); } while(0)
    PARAM();
    for(;;) {
        uint32_t n=block-at;if(n>UM_FLAC_SLICE)n=UM_FLAC_SLICE;
        uint32_t from=in_slice;
        while(in_slice<n) {
            while(!left) { if(!--parts) return UM_E_FORMAT;left=part;PARAM(); }
            uint32_t take=n-in_slice;if(take>left)take=left;
            if(escaped) for(uint32_t i=0;i<take;i++) x[in_slice+i]=signed_bits(s,raw);
            else if((e=residual_run(s,x+in_slice,take,k))) return e;
            in_slice+=take;left-=take;
        }
        if(s->error<0) return s->error;
        if(order && n>from) (wide?predict64:predict32)(x+from,n-from,f->coef,order,shift);
        int32_t keep[UM_FLAC_MAX_ORDER];
        /* keep the prediction context before the output changes the slice */
        if(at+n<block) memcpy(keep,x+n-UM_FLAC_MAX_ORDER,sizeof(keep));
        if((e=slice_out(&out,at,x,n))) return e;
        at+=n;if(at==block) return 0;
        memcpy(f->history,keep,sizeof(keep));in_slice=0;
        if(s->yield) s->yield(s->ctx);
    }
#undef PARAM
}
int um_flac_frame(um_flac *f,um_source *s,const um_flac_io *io) {
    for(;;) {
        if(f->total && f->block && f->sample+f->block>=f->total) return UM_EOF;
        int e=sync(f,s,1u<<20);if(e) return e;
        e=0;
        for(unsigned ch=0;ch<f->channels && !e;ch++) e=subframe(f,s,io,ch);
        if(!e) {
            um_bits_align(s);
            uint16_t actual=um_crc_stop(s);
            uint32_t want=um_bits(s,16);
            if(s->error && s->have<0) return s->error;
            if(actual==want) return 0;
            ++f->bad_frames;return s->error<0?s->error:0;   /* already sounding */
        }
        if(e!=UM_E_FORMAT) return e;
        if(s->error<0) return s->error;
        ++f->bad_frames;
        if(s->error==UM_EOF && s->at==s->fill && s->have<=0) return UM_EOF;
    }
}
int um_flac_seek(um_flac *f,um_source *s,uint64_t target) {
    if(!s->seek) return UM_E_UNSUPPORTED;
    if(f->total && target>=f->total) target=f->total-1;
    uint32_t low=f->first_frame,high=s->size;      /* the frame starts in [low,high) */
    uint64_t low_sample=0,high_sample=f->total;
    for(unsigned pass=0;pass<40 && high-low>4096u;pass++) {
        uint32_t at=low+(high-low)/2u;
        /* Interpolate first, halve when that converges slowly. */
        if(high_sample>low_sample && pass<8) {
            at=low+(uint32_t)((uint64_t)(high-low)*(target-low_sample)/(high_sample-low_sample));
            at=at>low+4096u?at-4096u:low+(high-low)/8u;
        }
        int e=um_source_seek(s,at);if(e) return e;
        e=sync(f,s,1u<<20);
        if(e<0 && e!=UM_E_FORMAT) return e;
        if(e || f->sample>target) { high=at;if(!e && f->sample<high_sample) high_sample=f->sample; }
        else {
            low=f->frame_at;low_sample=f->sample;
            if(f->sample+f->block>target) break;
            if(high<=low) high=low+1u;
        }
    }
    int e=um_source_seek(s,low);if(e) return e;
    do { if((e=sync(f,s,1u<<20))) return e; } while(f->sample+f->block<=target);
    f->block=0;                                    /* not decoded yet */
    return um_source_seek(s,f->frame_at);
}
