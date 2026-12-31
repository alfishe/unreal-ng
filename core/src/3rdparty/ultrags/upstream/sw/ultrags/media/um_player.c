/* SPDX-License-Identifier: GPL-2.0-or-later
 * This program is free software under GPL version 2 or any later version.
 */
#include "um_player.h"
#include "um_text.h"
#include "diskio.h"
#include "ultrags_protocol.h"
#include <string.h>

#define P ug_media
#define PCM_RING_DEFAULT (512u*1024u)

void um_player_init(void *decoder_memory) {
    memset(&P,0,sizeof(P));P.decoder=decoder_memory;
    P.fs_unit[0]=P.fs_unit[1]=P.dir_unit=UM_UNITS;
}
static void put16(uint8_t *p,uint16_t v) { p[0]=(uint8_t)v;p[1]=(uint8_t)(v>>8); }
static void put32(uint8_t *p,uint32_t v) { put16(p,(uint16_t)v);put16(p+2,(uint16_t)(v>>16)); }

/* --- volumes ------------------------------------------------------------ */
void um_medium(unsigned unit,bool usb,uint32_t sectors) {
    if(unit>=UM_UNITS) return;
    um_unit *u=&P.unit[unit];
    if(!sectors && u->state==UM_UNIT_EMPTY) return;
    u->state=sectors?UM_UNIT_PRESENT:UM_UNIT_EMPTY;
    u->usb=usb;u->sectors=sectors;u->fs=0;++u->change;
}
int um_reason(int e) {
    return e==UM_E_IO?UM_R_READ:e==UM_E_GONE?UM_R_REMOVED:e==UM_E_FORMAT?UM_R_DAMAGED:
        e==UM_E_UNSUPPORTED?UM_R_UNSUPPORTED:e==UM_E_MEMORY?UM_R_NO_MEMORY:e==UM_E_STOP?UM_R_STOPPED:UM_R_NONE;
}
static uint8_t wire(int reason) {
    switch(reason) {
    case UM_R_NONE: return UG_ERR_OK;
    case UM_R_NO_MEMORY: return UG_ERR_NO_MEMORY;
    case UM_R_NOT_A_TRACK: case UM_R_DAMAGED: case UM_R_UNSUPPORTED: return UG_ERR_FORMAT;
    case UM_R_STOPPED: return UG_ERR_CANCELLED;
    case UM_R_BUSY: return UG_ERR_BUSY;
    default: return UG_ERR_MEDIA;
    }
}
/* FatFs: logical drive 0 / 1 -> the unit mounted there */
DSTATUS disk_status(BYTE drive) {
    unsigned unit=P.fs_unit[drive];
    return unit<UM_UNITS && P.unit[unit].state!=UM_UNIT_EMPTY && P.unit[unit].change==P.fs_change[drive]?STA_PROTECT:STA_NODISK|STA_NOINIT;
}
DSTATUS disk_initialize(BYTE drive) { return disk_status(drive); }
DRESULT disk_read(BYTE drive,BYTE *dst,LBA_t lba,UINT count) {
    if(disk_status(drive)&STA_NODISK) return RES_NOTRDY;
    unsigned unit=P.fs_unit[drive];
    if(count>P.unit[unit].sectors || lba>P.unit[unit].sectors-count) return RES_PARERR;
    for(unsigned attempt=0;;attempt++) {
        /* an error would stick to the open file: give up only behind a failure */
        if(attempt && P.abort) return RES_ERROR;
        uint32_t start=um_time_us();
        int e=um_disk_read(unit,(uint32_t)lba,dst,count);
        uint32_t took=um_time_us()-start;
        P.read_us+=took;if(took>P.read_max_us)P.read_max_us=took;
        if(!e) { P.read_bytes+=count*512u;break; }
        if(e==UM_E_GONE || attempt==2) return e==UM_E_GONE?RES_NOTRDY:RES_ERROR;
        ++P.retries;um_yield();
    }
    /* taken out while the sector was on its way: do not trust it */
    return disk_status(drive)&STA_NODISK?RES_NOTRDY:RES_OK;
}
DRESULT disk_ioctl(BYTE drive,BYTE command,void *p) {
    (void)drive;(void)p;
    return command==CTRL_SYNC?RES_OK:RES_PARERR;
}
static int fat_reason(FRESULT r,unsigned slot) {
    if(r==FR_OK) return UM_R_NONE;
    if(P.abort) return UM_R_STOPPED;
    unsigned unit=P.fs_unit[slot];
    if(unit>=UM_UNITS || P.unit[unit].state==UM_UNIT_EMPTY || P.unit[unit].change!=P.fs_change[slot]) return UM_R_REMOVED;
    if(r==FR_NO_FILESYSTEM) return UM_R_NO_FILESYSTEM;
    if(r==FR_NO_FILE || r==FR_NO_PATH || r==FR_INVALID_NAME) return UM_R_NOT_FOUND;
    return UM_R_READ;
}
/* Mount `unit` as logical drive `slot`, unless it is there already. */
static int mount(unsigned slot,unsigned unit) {
    static const TCHAR *const drive[2]={"0:","1:"};
    if(unit>=UM_UNITS || P.unit[unit].state==UM_UNIT_EMPTY) return UM_R_NO_MEDIUM;
    if(P.fs_unit[slot]==unit && P.fs_change[slot]==P.unit[unit].change && P.fs[slot].fs_type) return UM_R_NONE;
    if(slot) P.dir_open=false;
    P.fs_unit[slot]=(uint8_t)unit;P.fs_change[slot]=P.unit[unit].change;
    FRESULT r=f_mount(&P.fs[slot],drive[slot],1);
    if(r!=FR_OK) {
        P.fs[slot].fs_type=0;
        int why=fat_reason(r,slot);
        if(why==UM_R_NO_FILESYSTEM || why==UM_R_READ) P.unit[unit].state=UM_UNIT_BAD;
        return why;
    }
    P.unit[unit].state=UM_UNIT_MOUNTED;P.unit[unit].fs=P.fs[slot].fs_type;
    return UM_R_NONE;
}
/* "N:" in front of the host's path (it writes \ or /, both are fine). */
static const char *full_path(unsigned slot,char out[UM_PATH_MAX+4]) {
    unsigned n=0;out[n++]=(char)('0'+slot);out[n++]=':';
    if(P.path[0]!='/' && P.path[0]!='\\') out[n++]='/';
    strcpy(out+n,P.path);
    return out;
}

/* --- requests about volumes and folders ---------------------------------- */
static int serve_volume(void) {
    um_unit *u=&P.unit[P.ask_unit];
    memset(P.reply,0,40);P.reply_length=40;
    int why=u->state==UM_UNIT_EMPTY?UM_R_NONE:mount(1,P.ask_unit);
    if(u->state==UM_UNIT_MOUNTED && !why) {
        DWORD serial=0;TCHAR label[34]={0};
        why=fat_reason(f_getlabel("1:",label,&serial),1);
        memcpy(P.reply+14,label,strnlen(label,24));put32(P.reply+10,(uint32_t)serial);
    }
    P.reply[0]=P.ask_unit;P.reply[1]=u->state==UM_UNIT_EMPTY?0:u->usb?1:2;P.reply[2]=u->state;P.reply[3]=u->fs;
    put16(P.reply+4,u->change);put32(P.reply+6,u->sectors);
    P.reply[38]=(uint8_t)why;
    return UM_R_NONE;               /* the answer itself says what is wrong */
}
static int serve_dir(void) {
    char path[UM_PATH_MAX+4];
    int why=mount(1,P.ask_unit);if(why) return why;
    uint16_t want=(uint16_t)P.ask_value;
    FILINFO info;FRESULT r;
    if(!P.dir_open || P.dir_unit!=P.ask_unit || P.dir_change!=P.unit[P.ask_unit].change ||
       want<P.dir_index || strcmp(P.dir_path,P.path)) {
        P.dir_open=false;
        r=f_opendir(&P.dir,full_path(1,path));
        if(r!=FR_OK) return fat_reason(r,1);
        strcpy(P.dir_path,P.path);P.dir_unit=P.ask_unit;P.dir_change=P.unit[P.ask_unit].change;
        P.dir_index=0;P.dir_open=true;P.entry.name[0]=0;
    }
    /* P.entry is entry number dir_index when it has a name */
    uint8_t *o=P.reply+4;unsigned count=0;bool end=false;
    for(;;) {
        if(!P.entry.name[0]) {
            r=f_readdir(&P.dir,&info);
            if(r!=FR_OK) { P.dir_open=false;return fat_reason(r,1); }
            if(!info.fname[0]) { end=true;break; }
            P.entry.size=info.fsize>UINT32_MAX?UINT32_MAX:(uint32_t)info.fsize;
            P.entry.date=info.fdate;P.entry.time=info.ftime;P.entry.attr=info.fattrib;
            strcpy(P.entry.name,info.fname);strcpy(P.entry.alt,info.altname);
            um_yield();
            if(P.abort) return UM_R_STOPPED;
        }
        if(P.dir_index>=want) {
            unsigned name=(unsigned)strlen(P.entry.name),alt=(unsigned)strlen(P.entry.alt);
            if(name>96) name=96;
            unsigned record=11u+name+alt;
            if((unsigned)(o-P.reply)+record>sizeof(P.reply)) break;
            put32(o,P.entry.size);put16(o+4,P.entry.date);put16(o+6,P.entry.time);
            o[8]=(uint8_t)(P.entry.attr|(name<strlen(P.entry.name)?0x80:0));
            o[9]=(uint8_t)name;o[10]=(uint8_t)alt;
            memcpy(o+11,P.entry.name,name);memcpy(o+11+name,P.entry.alt,alt);o+=record;
            ++count;
        }
        P.entry.name[0]=0;
        if(++P.dir_index==UINT16_MAX) { end=true;break; }
    }
    put16(P.reply,P.dir_index);P.reply[2]=(uint8_t)count;P.reply[3]=end;
    P.reply_length=(uint8_t)(o-P.reply);
    return UM_R_NONE;
}

/* --- the track ------------------------------------------------------------ */
static int file_error(FRESULT r) {
    int why=fat_reason(r,0);
    return why==UM_R_REMOVED?UM_E_GONE:why==UM_R_STOPPED?UM_E_STOP:UM_E_IO;
}
static int file_read(void *ctx,uint8_t *dst,uint32_t n) {
    (void)ctx;UINT got=0;
    /* end on a sector boundary: whole sectors then go straight to dst */
    uint32_t over=((uint32_t)f_tell(&P.file)+n)&511u;
    if(n>over) n-=over;
    FRESULT r=f_read(&P.file,dst,n,&got);
    return r==FR_OK?(int)got:file_error(r);
}
static int file_seek(void *ctx,uint32_t at) {
    (void)ctx;FRESULT r=f_lseek(&P.file,at);
    return r==FR_OK?0:file_error(r);
}
static int host_read(void *ctx,uint8_t *dst,uint32_t n) { (void)ctx;return um_feed_read(dst,n); }
static void source_yield(void *ctx) { (void)ctx;um_yield(); }
static int emit(void *ctx,const int16_t *pcm,uint32_t frames,uint8_t channels) {
    (void)ctx;
    if(P.abort) return UM_E_STOP;
    if(P.skip) {
        uint32_t k=P.skip>frames?frames:P.skip;
        P.skip-=k;frames-=k;pcm+=k*channels;
    }
    if(frames>P.left) frames=(uint32_t)P.left;
    if(!frames) return 0;
    P.left-=frames;
    return um_pcm_write(pcm,frames*2u*channels);
}
static int park(void *ctx,uint32_t at,const void *p,uint32_t n) { (void)ctx;return P.abort?UM_E_STOP:um_scratch_write(at,p,n); }
static int fetch(void *ctx,uint32_t at,void *p,uint32_t n) { (void)ctx;return um_scratch_read(at,p,n); }
static const um_flac_io flac_io={park,fetch,emit,NULL};

static void close_track(void) {
    um_pcm_close();
    if(P.open && !P.from_host) (void)f_close(&P.file);
    P.open=P.playing=P.ended=P.failed=P.from_host=false;P.format=UM_FMT_NONE;
    P.total=P.base=0;P.skip=0;P.bitrate=0;memset(P.text,0,sizeof(P.text));
}
/* An MP3 without an encoder table only has an estimate: play to the end. */
static bool exact_length(void) {
    return P.total && (P.format==UM_FMT_FLAC || P.decoder->mp3.delay);
}
/* Read tags, find the format, prepare the decoder; no PSRAM is taken yet. */
static int prepare(void) {
    um_source *s=&P.source;uint8_t head[10];
    um_source_init(s);s->yield=source_yield;
    if(P.from_host) { s->read=host_read;s->seek=NULL;s->size=UINT32_MAX; }
    else { s->read=file_read;s->seek=file_seek;s->size=P.file_size; }
    int e;uint32_t start=0;
    for(unsigned tags=0;;tags++) {
        if((e=um_source_bytes(s,head,10))) return e==UM_EOF?UM_E_FORMAT:e;
        if(memcmp(head,"ID3",3) || tags==4) break;
        uint32_t n=((uint32_t)(head[6]&127)<<21)|((uint32_t)(head[7]&127)<<14)|((uint32_t)(head[8]&127)<<7)|(head[9]&127u);
        if(P.from_host || tags) { if((e=um_source_skip(s,n))) return e==UM_EOF?UM_E_FORMAT:e; }
        else if((e=um_text_id3v2(s,head,n,P.text))) return e==UM_EOF?UM_E_FORMAT:e;
        start+=10u+n;
        if(!P.from_host && (e=um_source_seek(s,start))) return e;
    }
    bool flac=!memcmp(head,"fLaC",4);
    /* the ten bytes are given back: the buffer still has them */
    s->at-=10;
    if(flac) {
        if(!P.from_host) {
            if((e=um_text_vorbis(s,P.text))) return e==UM_EOF?UM_E_FORMAT:e;
            if((e=um_source_seek(s,start))) return e;
        }
        um_flac *f=&P.decoder->flac;
        if((e=um_flac_open(f,s))) return e;
        P.format=UM_FMT_FLAC;P.rate=f->rate;P.channels=f->channels;P.bits=f->bits;P.total=f->total;
        P.bitrate=P.total && !P.from_host?(uint32_t)((uint64_t)(P.file_size-f->first_frame)*8u*f->rate/P.total):0;
    } else {
        um_mp3 *m=&P.decoder->mp3;m->emit=emit;m->ctx=NULL;m->mad.f=&P.filter;
        if((e=um_mp3_open(m,s))) return e;
        P.format=UM_FMT_MP3;P.rate=m->rate;P.channels=m->nch;P.bits=16;P.total=m->total;P.bitrate=m->average;
        if(!P.from_host && !P.text[0][0] && !P.text[1][0]) {
            uint32_t back=um_source_tell(s);
            if((e=um_text_id3v1(s,P.file_size,P.text)) || (e=um_source_seek(s,back))) return e<0?e:UM_E_FORMAT;
        }
        P.skip=m->delay?m->delay+529u:0;    /* the decoder's own delay */
    }
    if(P.rate<8000 || P.rate>48000) return UM_E_UNSUPPORTED;
    P.left=exact_length()?P.total:UINT64_MAX;
    return 0;
}
static int serve_open(void) {
    char path[UM_PATH_MAX+4];
    close_track();
    P.from_host=P.feeding;
    if(!P.from_host) {
        int why=mount(0,P.ask_unit);if(why) return why;
        FRESULT r=f_open(&P.file,full_path(0,path),FA_READ);
        if(r!=FR_OK) return fat_reason(r,0);
        P.file_size=f_size(&P.file)>UINT32_MAX?UINT32_MAX:(uint32_t)f_size(&P.file);
        P.track_unit=P.ask_unit;P.track_change=P.unit[P.ask_unit].change;
    } else P.file_size=0;
    P.open=true;
    int e=prepare();
    if(e) {
        int why=e==UM_E_FORMAT || e==UM_EOF?UM_R_NOT_A_TRACK:um_reason(e);
        close_track();return why;
    }
    return UM_R_NONE;
}
static int seek_to(uint32_t ms) {
    if(P.from_host) return ms?UM_R_UNSUPPORTED:UM_R_NONE;
    uint64_t target=(uint64_t)ms*P.rate/1000u;int e;
    if(P.total && target>=P.total) target=P.total-1u;
    P.skip=0;P.ended=false;
    if(P.format==UM_FMT_FLAC) {
        um_flac *f=&P.decoder->flac;
        e=um_flac_seek(f,&P.source,target);
        if(e==UM_EOF) e=UM_E_FORMAT;
        P.base=target;P.skip=e?0:(uint32_t)(target-f->sample);
    } else {
        um_mp3 *m=&P.decoder->mp3;uint32_t lead=m->delay?m->delay+529u:0;
        e=um_mp3_seek(m,&P.source,target);
        /* after three silent frames the output starts here */
        uint64_t from=m->sample+(uint64_t)m->warm*m->frame_samples;
        P.skip=(uint32_t)(target+lead>from?target+lead-from:0);P.base=target;
    }
    P.left=exact_length()?P.total-P.base:UINT64_MAX;
    return e?um_reason(e):UM_R_NONE;
}
static int serve_start(void) {
    if(!P.open) return UM_R_NO_MEDIUM;
    um_pcm_close();
    uint32_t scratch=0,ring=PCM_RING_DEFAULT;
    if(P.format==UM_FMT_FLAC && P.channels==2) {
        scratch=UM_FLAC_SCRATCH(P.decoder->flac.max_block);
        /* a whole block must fit behind a full prefill */
        while(ring<P.decoder->flac.max_block*8u) ring*=2u;
    }
    uint8_t status=um_pcm_open(P.rate,P.channels,ring,scratch);
    while(status==UG_ERR_NO_MEMORY && ring>128u*1024u && ring/2u>=(scratch?P.decoder->flac.max_block*8u:0u))
        status=um_pcm_open(P.rate,P.channels,ring/=2u,scratch);
    if(status) return status==UG_ERR_BUSY?UM_R_BUSY:UM_R_NO_MEMORY;
    P.failed=false;
    int why=UM_R_NONE;
    if(P.ask_value || P.ended || P.base || P.decode_frames) why=seek_to(P.ask_value);
    if(why) { um_pcm_close();return why; }
    P.decode_us=P.decode_max_us=P.decode_frames=0;
    P.playing=true;P.ended=false;
    P.ask_status=um_pcm_start();
    if(P.ask_status) { um_pcm_close();P.playing=false;return UM_R_BUSY; }
    return UM_R_NONE;
}
static int serve_seek(void) {
    if(!P.open || !P.playing || !um_pcm_owned()) return UM_R_NO_MEDIUM;
    if(P.from_host) return UM_R_UNSUPPORTED;
    if(!um_pcm_flush()) return serve_start();
    int why=seek_to(P.ask_value);
    if(why) { P.failed=true;um_pcm_eof(); }
    return why;
}

/* --- a module into PSRAM --------------------------------------------------- */
static int serve_load(void) {
    char path[UM_PATH_MAX+4];
    if(P.loading) return UM_R_BUSY;
    int why=mount(1,P.ask_unit);if(why) return why;
    FRESULT r=f_open(&P.load,full_path(1,path),FA_READ);
    if(r!=FR_OK) return fat_reason(r,1);
    if(!f_size(&P.load) || f_size(&P.load)>UINT32_MAX) { (void)f_close(&P.load);return UM_R_NO_MEMORY; }
    P.load_size=(uint32_t)f_size(&P.load);P.load_at=0;
    P.ask_status=um_object_create(P.ask_kind,P.load_size,&P.load_handle);
    if(P.ask_status) { (void)f_close(&P.load);return UM_R_NO_MEMORY; }
    P.loading=true;
    put16(P.reply,P.load_handle);put32(P.reply+2,P.load_size);P.reply_length=6;
    return UM_R_NONE;
}
static void load_step(void) {
    UINT got=0;
    FRESULT r=f_read(&P.load,P.copy,sizeof(P.copy),&got);
    int e=r==FR_OK?0:UM_E_IO;
    if(!e && !got) e=UM_E_IO;                      /* shorter than its folder says */
    for(uint32_t at=0;!e && at<got;at+=256u) {
        uint32_t n=got-at>256u?256u:got-at;
        e=um_object_write(P.load_handle,P.load_at+at,P.copy+at,n);
    }
    P.load_at+=got;
    if(!e && P.load_at<P.load_size) return;
    if(e) P.reason=(uint8_t)(r==FR_OK?um_reason(e):fat_reason(r,1));
    (void)f_close(&P.load);
    um_object_done(P.load_handle,!e);P.loading=false;
}

/* --- the task --------------------------------------------------------------- */
static void serve(void) {
    int why=UM_R_NONE;P.ask_status=0;P.reply_length=0;
    switch(P.ask) {
    case UM_Q_VOLUME: why=serve_volume();break;
    case UM_Q_DIR: why=serve_dir();break;
    case UM_Q_OPEN: why=serve_open();break;
    case UM_Q_START: why=serve_start();break;
    case UM_Q_SEEK: why=serve_seek();break;
    case UM_Q_LOAD: why=serve_load();break;
    case UM_Q_CLOSE: P.feeding=false;close_track();break;
    default: break;
    }
    P.reason=(uint8_t)why;
    if(!P.ask_status) P.ask_status=wire(why);
    P.served=true;
}
static uint32_t frame_bytes(void) {
    return (P.format==UM_FMT_FLAC?P.decoder->flac.max_block:1152u)*2u*P.channels;
}
static bool decode_step(void) {
    if(!um_pcm_owned()) { P.playing=false;return false; }
    if(P.ended || P.failed || um_pcm_free()<frame_bytes()) return false;
    if(P.from_host && !um_feed_ready()) return false;
    uint32_t start=um_time_us();
    int e=P.format==UM_FMT_FLAC?um_flac_frame(&P.decoder->flac,&P.source,&flac_io):
                                um_mp3_frame(&P.decoder->mp3,&P.source);
    uint32_t took=um_time_us()-start;
    P.decode_us+=took;++P.decode_frames;if(took>P.decode_max_us)P.decode_max_us=took;
    if(P.format==UM_FMT_MP3 && P.decoder->mp3.vbr) P.bitrate=P.decoder->mp3.bitrate;
    if(e==UM_E_STOP) return false;
    if(e || !P.left) {
        if(e==UM_EOF || !e) P.ended=true;
        else { P.failed=true;P.reason=(uint8_t)um_reason(e); }
        um_pcm_eof();                              /* what is queued still plays */
        return false;
    }
    return true;
}
bool um_task_step(void) {
    P.in_task=true;
    P.abort=false;
    if(P.forget) { P.forget=false;P.ask=UM_Q_NONE;P.served=false; }
    um_disk_poll();
    bool more=false;
    if(P.ask && !P.served) { serve();more=true; }
    else {
        if(P.feeding && !P.open && um_feed_ready()) {
            /* a track from the host opens and starts by itself */
            P.ask_value=0;
            int why=serve_open();if(!why) why=serve_start();
            P.reason=(uint8_t)why;
            if(why) { P.feeding=false;P.failed=true; }
            more=true;
        }
        if(P.playing) more=decode_step();
        if(P.loading) { load_step();more=true; }
    }
    P.in_task=false;
    return more;
}
#include "ug_media_port.inc"
