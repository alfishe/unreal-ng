/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Stand-in for the Pico SDK header: the vendored code only needs the microsecond timer, which here is the
 * card's virtual time (ultragscard.c), never a wall clock. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define time_us_32 ug_hal_time_us_32
uint32_t ug_hal_time_us_32(void);
