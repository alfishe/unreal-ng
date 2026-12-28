/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Per-card state of ug_opl.c: its file-scope variables, unchanged. */
#pragma once
#include "ug_current.h"

typedef struct { uint32_t started; uint8_t value; bool running, masked, overflow; } timer;
struct ug_opl_state {
    ug_opl_queue queue;
    uint8_t address;
    uint32_t volume;
    bool sounding, initialized;
    OPL synth;
    int32_t output[128], source[135];
    unsigned residue;
    int32_t first, second;
    bool primed;
    timer timers[2];
    uint8_t ug_opl_status_value;
    bool ug_opl_timer_poll_needed;
    uint32_t ug_opl_timer_deadline;
};

#define queue (ug_current->opl->queue)
#define address (ug_current->opl->address)
#define volume (ug_current->opl->volume)
#define sounding (ug_current->opl->sounding)
#define initialized (ug_current->opl->initialized)
#define synth (ug_current->opl->synth)
#define output (ug_current->opl->output)
#define source (ug_current->opl->source)
#define residue (ug_current->opl->residue)
#define first (ug_current->opl->first)
#define second (ug_current->opl->second)
#define primed (ug_current->opl->primed)
#define timers (ug_current->opl->timers)
#define ug_opl_status_value (ug_current->opl->ug_opl_status_value)
#define ug_opl_timer_poll_needed (ug_current->opl->ug_opl_timer_poll_needed)
#define ug_opl_timer_deadline (ug_current->opl->ug_opl_timer_deadline)
