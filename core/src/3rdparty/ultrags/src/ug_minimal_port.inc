/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Ours, included at the end of ug_minimal.c: save / load (no pointers here), side-effect-free reads, report. */

size_t ug_minimal_state_size(void) { return sizeof(struct ug_minimal_state); }
void ug_minimal_state_save(uint8_t *out) { memcpy(out,ug_current->minimal,sizeof(struct ug_minimal_state)); }
void ug_minimal_state_load(const uint8_t *in) { memcpy(ug_current->minimal,in,sizeof(struct ug_minimal_state)); }

static uint8_t ug_minimal_status_byte(void) {
    unsigned current=frame_state;
    return (current==IDLE && !transport_fault && !ug_config_busy(&ug_cfg)?1:0)|(current==EXEC?2:0)|(current==REPLY?4:0)|(transport_fault?0:ug_storage_grant())|(error?32:0)|(gs_error?64:0)|(ug_storage_audio_active()?128:0);
}

/* What ug_minimal_read_decoded() would return, changing nothing. */
uint8_t ug_minimal_peek(int decoded) {
    if(transport_fault && (decoded==0 || decoded==3 || decoded==0x13))return 255;
    switch(decoded) {
    case 0: return ug_storage_bulk()?ug_storage_peek_data():255;
    case 1: return ug_minimal_status_byte();
    case 3: return frame_state==REPLY?response[read_index]:255;
    case 4: return snap_index;
    case 5: return snap_index==64?255:ug_storage_snap_byte(snap_index);
    case 6: return error;
    case 7: return gs_error;
    case 8: return 1;
    case 9: return 0;
    case 0x13:
        if(!ug_storage_transfer())return gs_out;
        if(ug_storage_bulk() || ug_storage_grant()!=16 || (!(gs_status()&128) && ug_storage_read_available()))return 255;
        return ug_storage_peek_data();
    case 0x1b: return ug_minimal_peek_gs_status();
    default: return 0;
    }
}

/* Anything dispatch has to advance. */
bool ug_minimal_work(void) { return ug_minimal_work_pending(); }

void ug_minimal_report(struct UltraGsStatus *out) {
    out->bootState=boot_state;out->status=ug_minimal_status_byte();out->lastError=error;out->gsError=gs_error;
    out->gsStatus=ug_minimal_peek_gs_status();out->frameState=(uint8_t)frame_state;
}
