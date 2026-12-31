/* SPDX-License-Identifier: GPL-2.0-or-later
 * What the libmad files in this directory need from the rest of the library. */
#pragma once
#include <string.h>
#include <limits.h>
#include "fixed.h"
#include "bit.h"
#include "huffman.h"
enum mad_error {
    MAD_ERROR_NONE=0,MAD_ERROR_BADSCFSI,MAD_ERROR_BADBIGVALUES,MAD_ERROR_BADBLOCKTYPE,
    MAD_ERROR_BADPART3LEN,MAD_ERROR_BADHUFFTABLE,MAD_ERROR_BADHUFFDATA,MAD_ERROR_BADSTEREO
};
