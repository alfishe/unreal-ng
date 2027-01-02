/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Ours, included at the end of um_player.c: save / load of the player, its decoder and FatFs. The pointers inside
 * all point into the same state (or at this file's functions); the blob has zeros there and says in ug_media_links
 * which ones were set. */

typedef struct {
    uint8_t volume[FF_VOLUMES], file, load, dir;
    uint16_t dir_item; /* dir.dir: 1 + the offset in fs[1].win, 0 = none */
} ug_media_links;

size_t ug_media_state_size(void) { return sizeof(struct ug_media_state)+sizeof(ug_media_links); }
void ug_media_state_init(void) {
    memset(ug_current->media,0,sizeof(*ug_current->media));
    um_player_init(&ug_current->media->decoder);
}
static void ug_media_unbind(struct ug_media_state *m) {
    um_player *p=&m->player;
    p->decoder=NULL;p->source.read=NULL;p->source.seek=NULL;p->source.yield=NULL;p->source.ctx=NULL;
    for(unsigned i=0;i<FF_VOLUMES;i++) m->ff_volumes[i]=NULL;
    p->file.obj.fs=NULL;p->load.obj.fs=NULL;p->dir.obj.fs=NULL;p->dir.dir=NULL;
    /* f_mount points a volume at the card's name buffers (FF_USE_LFN 1): addresses, not state */
    for(unsigned i=0;i<sizeof(p->fs)/sizeof(p->fs[0]);i++) {p->fs[i].lfnbuf=NULL;p->fs[i].dirbuf=NULL;}
    if(p->format==UM_FMT_MP3) {
        um_mp3 *d=&m->decoder.mp3;
        d->mad.f=NULL;d->mad.owner=NULL;d->emit=NULL;d->ctx=NULL;d->source=NULL;
    } else if(p->format==UM_FMT_NONE) memset(&m->decoder,0,sizeof(m->decoder)); /* what an earlier track left */
}
static void ug_media_rebind(struct ug_media_state *m,const ug_media_links *l) {
    um_player *p=&m->player;
    p->decoder=&m->decoder;
    if(p->open) {
        p->source.yield=source_yield;
        p->source.read=p->from_host?host_read:file_read;p->source.seek=p->from_host?NULL:file_seek;
    }
    for(unsigned i=0;i<FF_VOLUMES;i++) m->ff_volumes[i]=l->volume[i]?&p->fs[i]:NULL;
    p->file.obj.fs=l->file?&p->fs[0]:NULL;
    p->load.obj.fs=l->load?&p->fs[1]:NULL;
    p->dir.obj.fs=l->dir?&p->fs[1]:NULL;
    p->dir.dir=l->dir_item?p->fs[1].win+l->dir_item-1:NULL;
    /* A mounted volume uses this card's name buffers, not those of the card the state came from */
    for(unsigned i=0;i<sizeof(p->fs)/sizeof(p->fs[0]);i++)
        if(p->fs[i].fs_type) {p->fs[i].lfnbuf=m->ff_name_buffer;p->fs[i].dirbuf=m->ff_dir_buffer;}
    if(p->format==UM_FMT_MP3) {
        um_mp3 *d=&m->decoder.mp3;
        d->mad.f=&p->filter;d->mad.owner=d;d->emit=emit;d->source=&p->source;
    }
}
void ug_media_state_save(uint8_t *out) {
    struct ug_media_state *m=ug_current->media;
    const um_player *p=&m->player;
    ug_media_links l;memset(&l,0,sizeof(l));
    for(unsigned i=0;i<FF_VOLUMES;i++) l.volume[i]=m->ff_volumes[i]!=NULL;
    l.file=p->file.obj.fs!=NULL;l.load=p->load.obj.fs!=NULL;l.dir=p->dir.obj.fs!=NULL;
    l.dir_item=p->dir.dir?(uint16_t)(p->dir.dir-p->fs[1].win+1):0;
    ug_media_unbind(m);
    memcpy(out,m,sizeof(*m));memcpy(out+sizeof(*m),&l,sizeof(l));
    ug_media_rebind(m,&l);
}
void ug_media_state_load(const uint8_t *in) {
    struct ug_media_state *m=ug_current->media;
    ug_media_links l;memcpy(&l,in+sizeof(*m),sizeof(l));
    memcpy(m,in,sizeof(*m));
    ug_media_rebind(m,&l);
}
