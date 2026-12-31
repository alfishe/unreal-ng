/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The card whose state the vendored code works on. Every entry of ultragscard.c sets it for the duration of
 * the call, so the upstream functions keep their signatures. Upstream's file-scope variables are the members of
 * the per-module state structs hanging off it (the macros in ug_*_state.h). */
#pragma once
#include "ug_config.h"
#include "ug_thread.h"
#include "ultrags/ultragscard.h"

struct ug_storage_state;
struct ug_minimal_state;
struct ug_opl_state;
struct ug_media_state;
struct ug_psram_s;

typedef struct ug_modules {
    struct ug_storage_state *storage;
    struct ug_minimal_state *minimal;
    struct ug_opl_state *opl;
    struct ug_media_state *media;
    bool media_fitted; /* the firmware was built with the media player (UltraGsConfig::media) */
    ug_config *cfg;
    struct ug_psram_s *psram;
} ug_modules;

extern UG_THREAD_LOCAL ug_modules *ug_current;

/* ug_config.h declares "extern ug_config ug_cfg" upstream. */
#define ug_cfg (*ug_current->cfg)

/* Implemented by ug_*_port.inc: allocation size, power-on values, save and load without raw pointers. */
size_t ug_storage_state_size(void);
void ug_storage_state_init(void);
void ug_storage_state_save(uint8_t *out);
void ug_storage_state_load(const uint8_t *in);
size_t ug_minimal_state_size(void);
void ug_minimal_state_save(uint8_t *out);
void ug_minimal_state_load(const uint8_t *in);
size_t ug_opl_state_size(void);
void ug_opl_state_init(void);
void ug_opl_state_save(uint8_t *out);
void ug_opl_state_load(const uint8_t *in);
size_t ug_media_state_size(void);
void ug_media_state_init(void);
void ug_media_state_save(uint8_t *out);
void ug_media_state_load(const uint8_t *in);
/* Reads without side effects (not even the statistics counters) and report fields. */
uint8_t ug_storage_peek_data(void);
void ug_storage_report(struct UltraGsStatus *out);
uint8_t ug_minimal_peek(int decoded);
void ug_minimal_report(struct UltraGsStatus *out);
bool ug_minimal_work(void);
uint8_t ug_opl_peek_status(uint32_t now);
void ug_storage_media_report(struct UltraGsMediaStatus *out);
void ug_storage_media_reset(void);
