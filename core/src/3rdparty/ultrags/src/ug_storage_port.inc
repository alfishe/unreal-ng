/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Ours, included at the end of ug_storage.c (it needs that file's static functions): power-on values of the
 * state, save / load with the pointers taken out and put back, side-effect-free reads, the report. */

/* "ps" is also a member name of ug_memory_job_t, used below. */
#undef ps

size_t ug_storage_state_size(void) { return sizeof(struct ug_storage_state); }

void ug_storage_state_init(void) {
    /* The caller zeroed the struct; these are upstream's non-zero initializers. */
    legacy_automatic=true;next_play_id=next_fx_id=1;
    music_master=fx_master=music_gain=fx_gain=64;main_volume=100;
}

static void ug_storage_unbind(void) {
    mixer.mem.read=NULL;mixer.mem.write=NULL;mixer.mem.ctx=NULL;mixer.fm=NULL;
    if(tracker.s3m) { tracker.engine.s3m.read=NULL;tracker.engine.s3m.ctx=NULL; }
    else { tracker.engine.mod.read=NULL;tracker.engine.mod.read_ctx=NULL; }
    job.ps=NULL;ug_current->storage->ps=NULL;
}

static void ug_storage_rebind(void) {
    ug_current->storage->ps=ug_current->psram;job.ps=ug_current->psram;
    if(mixer_ready)mixer.mem.read=audio_mem_read;
    if(tracker.s3m) { tracker.engine.s3m.read=s3m_player_read;tracker.engine.s3m.ctx=NULL; }
    else { tracker.engine.mod.read=mod_player_read;tracker.engine.mod.read_ctx=&mod_object; }
}

void ug_storage_state_save(uint8_t *out) {
    ug_storage_unbind();
    memcpy(out,ug_current->storage,sizeof(struct ug_storage_state));
    ug_storage_rebind();
}

void ug_storage_state_load(const uint8_t *in) {
    memcpy(ug_current->storage,in,sizeof(struct ug_storage_state));
    ug_storage_rebind();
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
