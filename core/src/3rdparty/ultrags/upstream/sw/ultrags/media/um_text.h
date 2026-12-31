/* SPDX-License-Identifier: GPL-2.0-or-later
 * This program is free software under GPL version 2 or any later version.
 *
 * Title, artist and album of a track as CP866, the host's own character set.
 */
#pragma once
#include "um_source.h"
#define UM_TEXT 64
int um_text_id3v2(um_source *s,const uint8_t head[10],uint32_t size,char text[3][UM_TEXT]);
int um_text_id3v1(um_source *s,uint32_t file_size,char text[3][UM_TEXT]);
/* The source stands at "fLaC". */
int um_text_vorbis(um_source *s,char text[3][UM_TEXT]);
/* encoding: 0 = Latin-1 or CP1251, 1 = UTF-16 with BOM, 2 = UTF-16BE, 3 = UTF-8 */
void um_text_convert(char out[UM_TEXT],const uint8_t *in,uint32_t n,unsigned encoding);
