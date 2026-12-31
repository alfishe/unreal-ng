/* SPDX-License-Identifier: GPL-2.0-or-later
 * This program is free software under GPL version 2 or any later version.
 */
#include "um_text.h"
#include "ff.h"
#include <string.h>
/* CP1251 80h..BFh; C0h..FFh are U+0410..U+044F */
static const uint16_t cp1251[64]={
    0x402,0x403,0x201a,0x453,0x201e,0x2026,0x2020,0x2021,0x20ac,0x2030,0x409,0x2039,0x40a,0x40c,0x40b,0x40f,
    0x452,0x2018,0x2019,0x201c,0x201d,0x2022,0x2013,0x2014,0,0x2122,0x459,0x203a,0x45a,0x45c,0x45b,0x45f,
    0xa0,0x40e,0x45e,0x408,0xa4,0x490,0xa6,0xa7,0x401,0xa9,0x404,0xab,0xac,0xad,0xae,0x407,
    0xb0,0xb1,0x406,0x456,0x491,0xb5,0xb6,0xb7,0x451,0x2116,0x454,0xbb,0x458,0x405,0x455,0x457
};
static char oem(uint32_t u) {
    if(u<0x20) return ' ';
    if(u<0x80) return (char)u;
    switch(u) {                     /* typographic characters CP866 lacks */
    case 0x2018: case 0x2019: case 0x201a: return '\'';
    case 0x201c: case 0x201d: case 0x201e: case 0xab: case 0xbb: return '"';
    case 0x2010: case 0x2011: case 0x2012: case 0x2013: case 0x2014: return '-';
    case 0x2026: return '.';
    case 0xa0: return ' ';
    }
    WCHAR c=u<0x10000?ff_uni2oem((DWORD)u,FF_CODE_PAGE):0;
    return c && c<256?(char)c:'?';
}
void um_text_convert(char out[UM_TEXT],const uint8_t *in,uint32_t n,unsigned encoding) {
    unsigned o=0;uint32_t i=0;bool big=encoding==2,cyrillic=false;
    if(encoding==1 && n>=2) { big=in[0]==0xfe;if((in[0]==0xfe && in[1]==0xff) || (in[0]==0xff && in[1]==0xfe)) i=2; }
    if(!encoding) {
        /* Tags marked Latin-1 but written on a Russian system: most of the
         * letters are then above BFh. */
        unsigned high=0,letters=0;
        for(uint32_t k=0;k<n;k++) { if(in[k]>=0xc0) ++high;if(in[k]>=0xc0 || (in[k]|32)>='a') ++letters; }
        cyrillic=high*2u>letters;
    }
    while(i<n && o<UM_TEXT-1) {
        uint32_t u;
        if(encoding==1 || encoding==2) {
            if(i+1>=n) break;
            u=big?((uint32_t)in[i]<<8)|in[i+1]:((uint32_t)in[i+1]<<8)|in[i];i+=2;
            if(u>=0xd800 && u<0xdc00) { i+=2;u=0xfffd; }
        } else if(encoding==3) {
            u=in[i++];
            if(u>=0x80) {
                unsigned more=u>=0xf0?3:u>=0xe0?2:1;
                u&=0x3fu>>more;
                while(more-- && i<n && (in[i]&0xc0)==0x80) u=(u<<6)|(in[i++]&63u);
            }
        } else {
            u=in[i++];
            if(cyrillic && u>=0x80) u=u>=0xc0?u-0xc0+0x410:cp1251[u-0x80];
        }
        if(!u) break;
        out[o++]=oem(u);
    }
    while(o && out[o-1]==' ') --o;
    out[o]=0;
}
/* n bytes of a value: what does not fit in `b` is skipped */
static int value(um_source *s,uint32_t n,uint8_t b[132],uint32_t *kept) {
    uint32_t k=n>132u?132u:n;int e=um_source_bytes(s,b,k);*kept=k;
    return e?e:um_source_skip(s,n-k);
}
int um_text_id3v2(um_source *s,const uint8_t head[10],uint32_t size,char text[3][UM_TEXT]) {
    uint8_t b[132];int e;uint32_t kept;bool old=head[3]==2;
    if(head[3]<2 || head[3]>4) return 0;
    if((head[5]&0x40) && !old) {    /* extended header */
        if((e=um_source_bytes(s,b,4))) return e;
        uint32_t n=head[3]==4?(((uint32_t)b[0]<<21)|((uint32_t)b[1]<<14)|((uint32_t)b[2]<<7)|b[3]):
            (((uint32_t)b[0]<<24)|((uint32_t)b[1]<<16)|((uint32_t)b[2]<<8)|b[3])+4u;
        if(n<4 || n>size) return 0;
        size-=n;if((e=um_source_skip(s,n-4u))) return e;
    }
    uint32_t fixed=old?6u:10u;
    while(size>=fixed) {
        if((e=um_source_bytes(s,b,fixed))) return e;
        size-=fixed;
        if(!b[0]) return 0;
        uint32_t n=old?((uint32_t)b[3]<<16)|((uint32_t)b[4]<<8)|b[5]:
            head[3]==4?(((uint32_t)b[4]&127)<<21)|(((uint32_t)b[5]&127)<<14)|(((uint32_t)b[6]&127)<<7)|(b[7]&127u):
            ((uint32_t)b[4]<<24)|((uint32_t)b[5]<<16)|((uint32_t)b[6]<<8)|b[7];
        if(n>size) return 0;
        static const char ids[3][2][5]={{"TT2","TIT2"},{"TP1","TPE1"},{"TAL","TALB"}};
        int which=-1;
        for(int i=0;i<3;i++) if(!memcmp(b,ids[i][!old],old?3:4)) which=i;
        if(which>=0 && n>1) {
            if((e=value(s,n,b,&kept))) return e;
            um_text_convert(text[which],b+1,kept-1u,b[0]>3?0:b[0]);
        } else if((e=um_source_skip(s,n))) return e;
        size-=n;
        if(text[0][0] && text[1][0] && text[2][0]) return 0;
    }
    return 0;
}
int um_text_id3v1(um_source *s,uint32_t file_size,char text[3][UM_TEXT]) {
    uint8_t b[93];int e;
    if(file_size<128u) return 0;
    if((e=um_source_seek(s,file_size-128u)) || (e=um_source_bytes(s,b,93))) return e;
    if(memcmp(b,"TAG",3)) return 0;
    for(unsigned i=0;i<3;i++) um_text_convert(text[i],b+3+30*i,30,0);
    return 0;
}
int um_text_vorbis(um_source *s,char text[3][UM_TEXT]) {
    uint8_t b[132];int e;uint32_t kept;
    if((e=um_source_bytes(s,b,4))) return e;
#define LE32(p) ((uint32_t)(p)[0]|((uint32_t)(p)[1]<<8)|((uint32_t)(p)[2]<<16)|((uint32_t)(p)[3]<<24))
    for(bool last=false;!last;) {
        if((e=um_source_bytes(s,b,4))) return e;
        last=b[0]>>7;uint32_t n=((uint32_t)b[1]<<16)|((uint32_t)b[2]<<8)|b[3];
        if((b[0]&127)!=4) { if((e=um_source_skip(s,n))) return e;continue; }
        if(n<8) return 0;
        if((e=um_source_bytes(s,b,4))) return e;
        uint32_t vendor=LE32(b);n-=4;if(vendor>n-4u) return 0;
        if((e=um_source_skip(s,vendor)) || (e=um_source_bytes(s,b,4))) return e;
        n-=vendor+4u;uint32_t count=LE32(b);
        while(count-- && n>=4) {
            if((e=um_source_bytes(s,b,4))) return e;
            uint32_t k=LE32(b);n-=4;if(k>n) return 0;
            n-=k;if((e=value(s,k,b,&kept))) return e;
            static const char names[3][8]={"TITLE=","ARTIST=","ALBUM="};
            for(unsigned i=0;i<3;i++) {
                unsigned c=0;
                while(names[i][c] && c<kept && (b[c]>='a' && b[c]<='z'?b[c]-32:b[c])==names[i][c]) ++c;
                if(!names[i][c] && !text[i][0]) um_text_convert(text[i],b+c,kept-c,3);
            }
        }
        return 0;
    }
    return 0;
}
