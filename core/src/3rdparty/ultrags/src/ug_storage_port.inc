/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Ours, included at the end of ug_storage.c (it needs that file's static functions): power-on values of the
 * state, save / load with the pointers taken out and put back, side-effect-free reads, the report. */

/* "ps" is also a member name of ug_memory_job_t, used below. */
#undef ps

size_t ug_storage_state_size(void) { return sizeof(struct ug_storage_state)+1; }

void ug_storage_state_init(void) {
    /* The caller zeroed the struct; these are upstream's non-zero initializers. */
    legacy_automatic=true;next_play_id=next_fx_id=1;
    feed=&stream;
    music_master=fx_master=music_gain=fx_gain=64;main_volume=100;
}

static void ug_storage_unbind(void) {
    mixer.mem.read=NULL;mixer.mem.write=NULL;mixer.mem.ctx=NULL;mixer.fm=NULL;
    if(tracker.s3m) { tracker.engine.s3m.read=NULL;tracker.engine.s3m.ctx=NULL; }
    else { tracker.engine.mod.read=NULL;tracker.engine.mod.read_ctx=NULL; }
    job.ps=NULL;ug_current->storage->ps=NULL;feed=NULL;
}

static void ug_storage_rebind(void) {
    ug_current->storage->ps=ug_current->psram;job.ps=ug_current->psram;
    if(mixer_ready)mixer.mem.read=audio_mem_read;
    if(tracker.s3m) { tracker.engine.s3m.read=s3m_player_read;tracker.engine.s3m.ctx=NULL; }
    else { tracker.engine.mod.read=mod_player_read;tracker.engine.mod.read_ctx=&mod_object; }
}

/* The ring STREAM_FEED fills, in the byte after the struct */
void ug_storage_state_save(uint8_t *out) {
    uint8_t to_packed=feed==&packed;
    ug_storage_unbind();
    memcpy(out,ug_current->storage,sizeof(struct ug_storage_state));
    out[sizeof(struct ug_storage_state)]=to_packed;
    ug_storage_rebind();feed=to_packed?&packed:&stream;
}

void ug_storage_state_load(const uint8_t *in) {
    memcpy(ug_current->storage,in,sizeof(struct ug_storage_state));
    ug_storage_rebind();feed=in[sizeof(struct ug_storage_state)]?&packed:&stream;
}

/* The byte the next BULK / GS DATA read of a granted READ transfer returns. */
uint8_t ug_storage_peek_data(void) {
    if(ug_storage_grant()!=16 || !transfer.direction || transfer.done>=transfer.length)return 255;
    return transfer.buffers[1][transfer.done];
}

void ug_storage_report(struct UltraGsStatus *out) {
    out->poolBytes=store.pool;
    uint32_t freeBytes=0,largest=0;ug_store_space(&store,&freeBytes,&largest);
    out->freeBytes=freeBytes;out->largestFreeBytes=largest;out->objectCount=store.count;
    out->sessionId=store.session;out->memoryError=memory_error;out->audioError=audio_error;
    out->transferActive=ug_storage_transfer();
    out->musicState=foreground.state;out->musicKind=foreground.kind;out->musicId=foreground.id;
    out->musicHandle=foreground.handle;
    out->musicChannels=foreground.kind==2?foreground.logical_channels:foreground.channels;
    if(foreground.kind==2) {
        out->isS3m=tracker.s3m!=0;out->trackOrder=tracker.state.order;out->trackRow=tracker.state.row;
        out->trackTick=tracker.state.tick;out->trackSpeed=tracker.state.speed;out->trackBpm=tracker.state.bpm;
        out->songLength=foreground.mod_song_length;
    }
    bool used[UG_LANES]={0};
    for(unsigned n=0;n<=UG_LANES+4;n++) {
        const ug_instance *in=!n?&foreground:n<=UG_LANES?&fx[n-1]:&legacy_fx[n-UG_LANES-1];
        if(!in->active)continue;
        if(n)out->effectCount++;
        for(unsigned c=0;c<in->channels;c++)if(!used[in->voice[c]]) { used[in->voice[c]]=true;out->voicesInUse++; }
    }
    out->musicMaster=music_master;out->effectsMaster=fx_master;out->mainVolume=main_volume;
}

/* MEDIA_STATE and MEDIA_INFO without a request */
void ug_storage_media_report(struct UltraGsMediaStatus *out) {
    const um_player *p=&ug_media;
    for(unsigned i=0;i<ULTRAGS_MEDIA_UNITS;i++) {
        out->unit[i].state=p->unit[i].state;out->unit[i].usb=p->unit[i].usb;out->unit[i].filesystem=p->unit[i].fs;
        out->unit[i].changes=p->unit[i].change;out->unit[i].sectors=p->unit[i].sectors;
    }
    out->state=media_state_now();out->reason=p->reason;out->format=p->format;out->trackUnit=p->track_unit;
    out->fromHost=p->from_host;out->open=p->open;
    if(p->open) {
        out->channels=p->channels;out->bits=p->bits;out->rate=p->rate;out->bitrate=p->bitrate;
        out->positionMs=media_ms(p->base+um_pcm_position());out->durationMs=media_ms(p->total);
        out->badFrames=p->format==UM_FMT_FLAC?p->decoder->flac.bad_frames:p->decoder->mp3.bad_frames;
        memcpy(out->text,p->text,sizeof(out->text));
    }
    if(um_pcm_owned()) {
        out->bufferedBytes=ug_stream_fill(&stream);out->bufferBytes=stream.capacity;out->underruns=stream.underruns;
    }
    out->loading=p->loading;out->loadedBytes=p->load_at;out->loadBytes=p->load_size;
    out->decodedFrames=p->decode_frames;out->decodeUs=p->decode_us;out->decodeMaxUs=p->decode_max_us;
    out->readBytes=p->read_bytes;out->readUs=p->read_us;out->readMaxUs=p->read_max_us;out->readRetries=p->retries;
}
