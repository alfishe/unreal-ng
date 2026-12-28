/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Stand-in for the rp2040-psram driver header that ug_psram.h includes: the card's PSRAM is a plain array
 * (ultragscard.c implements the ug_psram_* functions), so these types only fill the upstream struct. */
#pragma once

typedef void *PIO;
typedef struct { int unused; } psram_spi_inst_t;
