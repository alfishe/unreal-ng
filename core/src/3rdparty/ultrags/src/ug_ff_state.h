/* SPDX-License-Identifier: GPL-2.0-or-later */
/* FatFs keeps its volume table, mount counter and name buffers in file-scope variables; here they belong to the
 * current card (ug_media_state.h). Included by ff.c after its own headers. */
#pragma once
#include "um_player.h"

#define FatFs (ug_current->media->ff_volumes)
#define Fsid (ug_current->media->ff_mount_id)
#define DirBuf (ug_current->media->ff_dir_buffer)
#define LfnBuf (ug_current->media->ff_name_buffer)
