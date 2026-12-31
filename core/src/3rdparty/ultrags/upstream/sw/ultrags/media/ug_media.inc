/* SPDX-License-Identifier: GPL-2.0-or-later
 * This program is free software under GPL version 2 or any later version.
 *
 * Part of ug_storage.c: the media player's PSRAM objects and its commands.
 * Decoded sound goes through the PCM stream of STREAM_*: the same ring, the
 * same resampler, the same foreground instance (CONTROL pauses and stops it).
 */
enum { MEDIA_FEED_BYTES=UG_MEDIA_FEED_MIN };

bool um_pcm_owned(void) { return media_handle && media_handle==stream_handle && ug_store_find(&store,media_handle); }
void um_pcm_close(void) {
    if(um_pcm_owned()) {
        if(foreground.kind==4 && foreground.handle==media_handle) {
            drop_instance(&foreground);memset(&foreground,0,sizeof(foreground));
        } else stream_destroy();
        /* a START that has not been applied yet must not come back */
        unsigned keep=0;
        for(unsigned i=0;i<event_count;i++) {
            if(events[i].op==UG_OP_STREAM_START && events[i].instance.handle==media_handle) ug_store_pin(&store,media_handle,false);
            else { if(keep!=i) events[keep]=events[i];++keep; }
        }
        event_count=keep;
        if(ug_store_find(&store,media_handle)) (void)ug_store_free(&store,media_handle);
        if(!event_count) project_playback();
        else if(pending_foreground.handle==media_handle) pending_foreground.active=0;
        update_playback_busy();
    }
    media_handle=0;media_play_id=0;media_scratch=0;
}
uint8_t um_pcm_open(uint32_t rate,uint8_t channels,uint32_t ring,uint32_t scratch) {
    if(stream_handle) return UG_ERR_BUSY;             /* the host's own STREAM_* */
    if(!mixer_ready) return memory_error?memory_error:UG_ERR_PSRAM;
    ug_object_t *o;uint8_t e=ug_store_reserve(&store,UG_KIND_PCM_STREAM,ring+scratch,&o);
    if(e) return e;
    /* a quarter of a second in front, then decode as far ahead as it fits */
    uint32_t prefill=(rate/4u)*2u*channels;
    if(ug_stream_init(&stream,o->offset,ring,prefill,prefill/2u&~3u,rate,channels,16,2)) {
        (void)ug_store_free(&store,o->handle);return UG_ERR_FORMAT;
    }
    stream_handle=media_handle=o->handle;media_scratch=ring;
    o->pcm=(ug_pcm_info){.rate=rate,.data_length=ring,.frames=ring/(2u*channels),.channels=channels,.bits=16,.sample_format=2};
    o->pcm_valid=1;o->pins=1;return 0;
}
bool um_pcm_flush(void) {
    if(!um_pcm_owned() || (foreground.handle==media_handle && !foreground.active)) return false;
    stream.published=stream.consumed=stream.position=0;
    stream.read_offset=stream.write_offset=0;stream.cache_length=0;
    stream.fraction=stream.residue=0;stream.have_first=stream.have_next=0;
    stream.eof=0;stream.buffering=1;return true;
}
void um_pcm_eof(void) { if(um_pcm_owned()) stream.eof=1; }
uint32_t um_pcm_free(void) { return um_pcm_owned()?ug_stream_free(&stream):0; }
uint64_t um_pcm_position(void) { return um_pcm_owned()?stream.position:0; }
int um_pcm_write(const int16_t *pcm,uint32_t bytes) {
    if(!um_pcm_owned()) return UM_E_STOP;
    ug_object_t *o=ug_store_find(&store,media_handle);
    if(bytes>ug_stream_free(&stream)) return UM_E_MEMORY;       /* never waits: see frame_bytes() */
    const uint8_t *p=(const uint8_t *)pcm;uint32_t at=stream.write_offset,left=bytes;
    while(left) {
        uint32_t n=left>256u?256u:left;if(n>stream.capacity-at)n=stream.capacity-at;
        if(ug_psram_write(ps,o->offset+at,p,n)) { stream.error=UG_ERR_PSRAM;ug_stat_add(10,1);return UM_E_MEMORY; }
        p+=n;left-=n;at+=n;if(at==stream.capacity)at=0;
    }
    if(bytes) ug_stream_publish(&stream,bytes);
    return 0;
}
static int scratch_at(uint32_t offset,uint32_t n,uint32_t *at) {
    if(!um_pcm_owned()) return UM_E_STOP;
    ug_object_t *o=ug_store_find(&store,media_handle);
    if(offset>o->size-media_scratch || n>o->size-media_scratch-offset) return UM_E_FORMAT;
    *at=o->offset+media_scratch+offset;return 0;
}
int um_scratch_write(uint32_t offset,const void *src,uint32_t n) {
    uint32_t at;int e=scratch_at(offset,n,&at);if(e) return e;
    return ug_psram_write(ps,at,src,n)?UM_E_MEMORY:0;
}
int um_scratch_read(uint32_t offset,void *dst,uint32_t n) {
    uint32_t at;int e=scratch_at(offset,n,&at);if(e) return e;
    return ug_psram_read(ps,at,dst,n)?UM_E_MEMORY:0;
}
uint8_t um_pcm_start(void) {
    if(!um_pcm_owned()) return UG_ERR_STATE;
    if(event_count==UG_AUDIO_EVENTS) return UG_ERR_BUSY;
    ug_object_t *o=ug_store_find(&store,media_handle);
    project_playback();
    ug_instance in=new_instance(o,instance_id(false),64,128,1);in.kind=4;
    if(!reserve_voices(&in,true,UINT16_MAX,false,0)) return UG_ERR_NO_VOICE;
    ug_store_pin(&store,o->handle,true);pending_foreground=in;stream.started=1;
    media_play_id=in.id;queue_event(UG_OP_STREAM_START,NULL,0,&in);
    return 0;
}
/* --- MEDIA_LOAD --- */
uint8_t um_object_create(uint8_t kind,uint32_t size,uint16_t *handle) {
    if(memory_error) return memory_error;
    ug_object_t *o;uint8_t e=ug_store_reserve(&store,kind,size,&o);if(e) return e;
    *handle=o->handle;return ug_store_pin(&store,o->handle,true);
}
int um_object_write(uint16_t handle,uint32_t offset,const uint8_t *src,uint32_t n) {
    ug_object_t *o=ug_store_find(&store,handle);
    if(!o || o->state || offset>o->size || n>o->size-offset) return UM_E_STOP;
    if(ug_psram_write(ps,o->offset+offset,src,n)) { ug_stat_add(10,1);return UM_E_MEMORY; }
    o->uploaded=offset+n;return 0;
}
void um_object_done(uint16_t handle,bool ok) {
    ug_object_t *o=ug_store_find(&store,handle);if(!o) return;
    ug_store_pin(&store,handle,false);if(!ok) o->state=2;
}
/* --- MEDIA_FEED --- */
static bool packed_live(void) { return packed_handle && ug_store_find(&store,packed_handle); }
static void packed_close(void) {
    if(packed_live()) {
        ug_object_t *o=ug_store_find(&store,packed_handle);
        while(o->pins) ug_store_pin(&store,packed_handle,false);
        (void)ug_store_free(&store,packed_handle);
    }
    packed_handle=0;memset(&packed,0,sizeof(packed));feed=&stream;
}
bool um_feed_ready(void) {
    return packed_live() && (packed.eof || ug_stream_fill(&packed)>=MEDIA_FEED_BYTES);
}
int um_feed_read(uint8_t *dst,uint32_t n) {
    uint32_t waited=um_time_us();
    for(;;) {
        if(!packed_live() || ug_media.abort) return UM_E_STOP;
        if(packed.error) return UM_E_MEMORY;
        uint32_t fill=ug_stream_fill(&packed);
        if(fill) {
            if(n>fill)n=fill;if(n>256u)n=256u;
            if(n>packed.capacity-packed.read_offset)n=packed.capacity-packed.read_offset;
            ug_object_t *o=ug_store_find(&store,packed_handle);
            if(ug_psram_read(ps,o->offset+packed.read_offset,dst,n)) return UM_E_MEMORY;
            packed.read_offset+=n;if(packed.read_offset==packed.capacity)packed.read_offset=0;
            packed.consumed+=n;packed.position=packed.consumed;return (int)n;
        }
        if(packed.eof) return 0;
        /* the host is late: silence, not an error, for half a minute */
        if(um_time_us()-waited>30000000u || !um_yield()) return UM_E_IO;
    }
}
/* --- commands --- */
static bool media_busy(void) {
    return ug_media.in_task || ug_media.ask || ug_media.loading || ug_media.playing || ug_media.feeding;
}
static void media_cancel(void) {
    /* the frame is gone (TRANSPORT_RESET); what the task does is wound up */
    if(ug_media.ask && !ug_media.forget) { ug_media.forget=true;ug_media.abort=true; }
}
static uint16_t media_change(void) {
    unsigned n=0;for(unsigned i=0;i<UM_UNITS;i++) n+=ug_media.unit[i].change;
    return (uint16_t)n;
}
static uint32_t media_ms(uint64_t frames) { return ug_media.rate?(uint32_t)(frames*1000u/ug_media.rate):0; }
static uint8_t media_state_now(void) {
    if(ug_media.failed && (!um_pcm_owned() || foreground.state==3 || foreground.state==4)) return UM_S_FAILED;
    if(!ug_media.open) return UM_S_IDLE;
    if(um_pcm_owned()) {
        bool mine=foreground.kind==4 && foreground.handle==media_handle;
        if(!mine) return UM_S_BUFFERING;               /* START is on its way */
        if(foreground.state==4) return UM_S_FAILED;
        if(foreground.state==3) return UM_S_ENDED;
        if(foreground.paused) return UM_S_PAUSED;
        return stream.buffering?UM_S_BUFFERING:UM_S_PLAYING;
    }
    return UM_S_READY;
}
static uint8_t media_flags(void) {
    return (uint8_t)((ug_media.from_host?1:0)|(ug_media.loading?2:0)|(ug_media.open && !ug_media.from_host?4:0));
}
static void media_post(uint8_t what,uint8_t unit,uint8_t kind,uint32_t value) {
    ug_media.ask_unit=unit;ug_media.ask_kind=kind;ug_media.ask_value=value;
    ug_media.served=false;ug_media.ask=what;
    /* these replace what is being decoded; the others wait for its frame */
    if(what==UM_Q_OPEN || what==UM_Q_START || what==UM_Q_SEEK || what==UM_Q_CLOSE) ug_media.abort=true;
}
static bool media_command(uint8_t op,const uint8_t *q,uint8_t n,uint8_t *r,uint8_t *len,uint8_t *status) {
    um_player *p=&ug_media;
    static const uint8_t lengths[]={0,1,0,3,2,4,4,0,2,2,0,4,0};
    if(op!=UG_OP_MEDIA_PATH && n!=lengths[op-UG_OP_MEDIA_INFO]) { *status=UG_ERR_LENGTH;return true; }
    if(op==UG_OP_MEDIA_INFO) {
        memset(r,0,UG_MEDIA_INFO_LEN);*len=UG_MEDIA_INFO_LEN;
        r[0]=UG_MEDIA_VERSION;r[1]=UM_UNITS;r[2]=3;r[3]=um_disk_ports();put16(r+4,media_change());
        for(unsigned i=0;i<UM_UNITS;i++) if(p->unit[i].state) { r[6+i]=p->unit[i].usb?1:2;r[12+i]=p->unit[i].state; }
        return true;
    }
    if(op==UG_OP_MEDIA_STATE) {
        memset(r,0,UG_MEDIA_STATE_LEN);*len=UG_MEDIA_STATE_LEN;
        r[0]=media_state_now();r[1]=p->reason;r[2]=p->format;r[3]=p->channels;r[4]=p->bits;r[5]=p->track_unit;
        put16(r+6,media_play_id);ug_put32(r+8,p->open?p->rate:0);
        ug_put32(r+12,media_ms(p->base+um_pcm_position()));ug_put32(r+16,media_ms(p->total));ug_put32(r+20,p->bitrate);
        if(um_pcm_owned()) { ug_put32(r+24,ug_stream_fill(&stream));ug_put32(r+28,stream.capacity);ug_put32(r+32,stream.underruns); }
        if(p->open) ug_put32(r+36,p->format==UM_FMT_FLAC?p->decoder->flac.bad_frames:p->decoder->mp3.bad_frames);
        put16(r+40,media_change());r[42]=media_flags();r[43]=p->ask;ug_put32(r+44,p->load_at);
        return true;
    }
    if(op==UG_OP_MEDIA_STATS) {
        ug_put32(r,p->decode_us);ug_put32(r+4,p->decode_max_us);ug_put32(r+8,p->decode_frames);
        ug_put32(r+12,p->read_bytes);ug_put32(r+16,p->read_us);ug_put32(r+20,p->read_max_us);ug_put32(r+24,p->retries);
        uint32_t extra[5];um_disk_stats(extra);for(unsigned i=0;i<5;i++) ug_put32(r+28+4*i,extra[i]);
        *len=UG_MEDIA_STATS_LEN;return true;
    }
    if(p->ask) {
        if(p->forget || !p->served) return false;
        if(op==UG_OP_MEDIA_FEED) goto feed_now;
        *status=p->ask_status;
        p->ask=UM_Q_NONE;p->served=false;
        if(*status) return true;
        switch(op) {
        case UG_OP_MEDIA_OPEN:
            memset(r,0,UG_MEDIA_TRACK_LEN);*len=UG_MEDIA_TRACK_LEN;
            r[0]=p->format;r[1]=p->channels;r[2]=p->bits;
            r[3]=(uint8_t)(1|(p->format==UM_FMT_MP3 && !p->decoder->mp3.frames?2:0));
            ug_put32(r+4,p->rate);ug_put32(r+8,media_ms(p->total));ug_put32(r+12,p->bitrate);ug_put32(r+16,p->file_size);
            break;
        case UG_OP_MEDIA_PLAY: put16(r,media_play_id);*len=2;break;
        case UG_OP_MEDIA_CLOSE: packed_close();break;
        case UG_OP_MEDIA_SEEK: break;
        default: memcpy(r,p->reply,p->reply_length);*len=p->reply_length;break;
        }
        return true;
    }
    if(__atomic_load_n(&busy,__ATOMIC_ACQUIRE) || ug_storage_transfer()) { *status=UG_ERR_BUSY;return true; }
    if(op==UG_OP_MEDIA_PATH) {
        if(n<2 || (q[0] && q[0]!=strlen(p->path)) || q[0]+(n-1u)>UM_PATH_MAX || memchr(q+1,0,n-1u)) { *status=n<2?UG_ERR_LENGTH:UG_ERR_RANGE;return true; }
        memcpy(p->path+q[0],q+1,n-1u);p->path[q[0]+n-1u]=0;
        r[0]=(uint8_t)strlen(p->path);*len=1;return true;
    }
    if(op==UG_OP_MEDIA_TEXT) {
        const char *t=q[0]<3?p->text[q[0]]:q[0]==3?p->path:NULL;
        if(!t || q[1]>strlen(t)) { *status=UG_ERR_RANGE;return true; }
        unsigned k=(unsigned)strlen(t)-q[1];if(k>120)k=120;
        r[0]=(uint8_t)strlen(t);memcpy(r+1,t+q[1],k);*len=(uint8_t)(k+1);return true;
    }
    if(op==UG_OP_MEDIA_VOLUME || op==UG_OP_MEDIA_DIR || op==UG_OP_MEDIA_OPEN || op==UG_OP_MEDIA_LOAD) {
        if(q[0]>=UM_UNITS) { *status=UG_ERR_RANGE;return true; }
    }
    switch(op) {
    case UG_OP_MEDIA_VOLUME: media_post(UM_Q_VOLUME,q[0],0,0);break;
    case UG_OP_MEDIA_DIR: media_post(UM_Q_DIR,q[0],0,get16(q+1));break;
    case UG_OP_MEDIA_OPEN:
        if(q[1]) { *status=UG_ERR_BAD_ARGUMENT;return true; }
        p->feeding=false;packed_close();media_post(UM_Q_OPEN,q[0],0,0);break;
    case UG_OP_MEDIA_PLAY:
        if(!p->open || p->from_host) { *status=UG_ERR_STATE;return true; }
        media_post(UM_Q_START,0,0,ug_get32(q));break;
    case UG_OP_MEDIA_SEEK:
        if(!um_pcm_owned()) { *status=UG_ERR_STATE;return true; }
        media_post(UM_Q_SEEK,0,0,ug_get32(q));break;
    case UG_OP_MEDIA_LOAD:
        if(q[1]!=0 && q[1]!=2 && q[1]!=3 && q[1]!=5) { *status=UG_ERR_BAD_ARGUMENT;return true; }
        media_post(UM_Q_LOAD,q[0],q[1],0);break;
    case UG_OP_MEDIA_CLOSE: media_post(UM_Q_CLOSE,0,0,0);break;
    case UG_OP_MEDIA_FEED:
        if(ug_get32(q)<2u*MEDIA_FEED_BYTES || ug_get32(q)>4u<<20) { *status=UG_ERR_BAD_ARGUMENT;return true; }
        media_post(UM_Q_CLOSE,0,0,0);break;
    }
    return false;
feed_now:
    p->ask=UM_Q_NONE;p->served=false;
    packed_close();
    {
        ug_object_t *o;*status=ug_store_reserve(&store,UG_KIND_MEDIA_STREAM,ug_get32(q),&o);
        if(*status) return true;
        (void)ug_stream_init(&packed,o->offset,ug_get32(q),1,0,8000,1,8,0);
        packed_handle=o->handle;o->pins=1;p->feeding=true;p->reason=UM_R_NONE;
        put16(r,o->handle);*len=2;
    }
    return true;
}
/* SAVE switches the XIP cache on and off again: the decoder's memory is lost. */
void ug_storage_media_reset(void) {
    um_pcm_close();packed_close();
    um_unit units[UM_UNITS];memcpy(units,ug_media.unit,sizeof(units));
    um_player_init(ug_media.decoder);memcpy(ug_media.unit,units,sizeof(units));
}
