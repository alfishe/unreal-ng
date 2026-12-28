/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Ours, included at the end of ug_opl.c: power-on values, save / load with emu8950's pointers taken out. */

size_t ug_opl_state_size(void) { return sizeof(struct ug_opl_state); }

void ug_opl_state_init(void) {
    volume=100;ug_opl_status_value=6;
    ug_opl_init();
}

/* Everything but the patch pointers is assigned again by each render before emu8950 reads it. */
static void ug_opl_clear_pointers(void) {
    synth.lfo_am_buffer_lsl3=NULL;synth.mod_buffer=NULL;synth.buffer=NULL;
    for(unsigned i=0;i<18;i++) {
        OPL_SLOT *slot=&synth.slot[i];
        slot->patch=NULL;slot->mod_buffer=NULL;slot->buffer=NULL;slot->buffer_mod_buffer_offset=0;
        slot->lfo_am_buffer_lsl3=NULL;slot->logsin_table=NULL;slot->efix_pm_table=NULL;slot->wav_or_table=NULL;
    }
}

static void ug_opl_bind_pointers(void) {
    for(unsigned i=0;i<18;i++)synth.slot[i].patch=&synth.slot[i].__patch;
}

void ug_opl_state_save(uint8_t *out) {
    ug_opl_clear_pointers();
    memcpy(out,ug_current->opl,sizeof(struct ug_opl_state));
    ug_opl_bind_pointers();
}

void ug_opl_state_load(const uint8_t *in) {
    memcpy(ug_current->opl,in,sizeof(struct ug_opl_state));
    ug_opl_bind_pointers();
}

uint8_t ug_opl_peek_status(uint32_t now) {
    unsigned flags=0;
    for(unsigned i=0;i<2;i++) {
        const timer *t=&timers[i];
        uint32_t period=(256u-t->value)*(i?320u:80u);
        if(t->overflow || (t->running && !t->masked && (uint32_t)(now-t->started)>=period))flags|=i?0x20:0x40;
    }
    return (uint8_t)(6|flags|(flags?0x80:0));
}
