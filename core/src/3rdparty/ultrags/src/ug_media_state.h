/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Per-card state of the media player: um_player.c's file-scope variable, the decoder's memory (the XIP RAM of the
 * card) and FatFs's private work area. Included by um_player.h, which declares the types. */
#pragma once
#include "ug_current.h"

/* MAXDIRB(FF_MAX_LFN) of ff.c */
#define UG_FF_DIR_BUFFER ((FF_MAX_LFN + 44U) / 15 * 32)

struct ug_media_state {
    um_player player;
    um_decoder decoder;
    FATFS *ff_volumes[FF_VOLUMES];
    WORD ff_mount_id;
    BYTE ff_dir_buffer[UG_FF_DIR_BUFFER];
    WCHAR ff_name_buffer[FF_MAX_LFN + 1];
};

#define ug_media (ug_current->media->player)
