/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Per-card state of ug_storage.c + ug_legacy.inc. The types are upstream's, moved here unchanged (anonymous
 * structs got a name); the members are upstream's file-scope variables. Renamed to avoid a clash with a struct
 * member of the same name: stats -> ug_counters, legacy -> legacy_gs, and the snapshot
 * member fx -> fxrec. */
#pragma once
#include <stddef.h>
#include "ug_current.h"
#include "um_player.h"

typedef struct {
    uint16_t id,handle,repeats;
    uint16_t voice[UG_LANES];
    uint8_t active,paused,priority,gain,pan,channels,flags,state,kind,legacy,legacy_fine;
    uint8_t logical_channels,s3m,music_channel[UG_LANES],side[UG_LANES];
    uint8_t align0;   /* ours: the alignment holes as members. An instance is built as a compound literal */
    uint16_t mod_song_length;
    uint16_t align1;  /* (new_instance): a member it does not name is 0, a hole keeps the stack's bytes (clang) */
    uint32_t offset;
    ug_pcm_info pcm; /* independent of the movable object table */
} ug_instance;
/* No hole left: a saved state copies the instances byte for byte */
_Static_assert(offsetof(ug_instance,mod_song_length)==offsetof(ug_instance,align0)+1,"ug_instance: a hole before mod_song_length");
_Static_assert(offsetof(ug_instance,offset)==offsetof(ug_instance,align1)+2,"ug_instance: a hole before offset");
_Static_assert(offsetof(ug_instance,pcm)==offsetof(ug_instance,offset)+4,"ug_instance: a hole before pcm");
_Static_assert(sizeof(ug_instance)==offsetof(ug_instance,pcm)+sizeof(ug_pcm_info),"ug_instance: a hole at the end");
enum { UG_AUDIO_EVENTS=16 };
typedef struct { uint8_t op,q[6]; ug_instance instance; } ug_audio_event;
/* NONE, PREPARING, ACK_PENDING, GRANTED, CRC_CHECKING, COMMITTING. The release of
 * GRANTED publishes the descriptor and SRAM; END revokes it before SPI. */
enum { T_NONE,T_PREP,T_ACK,T_GRANT,T_CHECK,T_COMMIT };
enum { T_CANCEL_REQUESTED=256,T_STAGING_FAULT=512 };
typedef struct {
    uint8_t buffers[2][1024];
    unsigned phase;
    uint32_t token, next_token, offset, expected_crc, last, cursor, crc;
    uint16_t handle, length, done;
    uint8_t direction, verified, fault, transport, streaming, buffer_index, stream_failure;
    bool cancelled_command;
} ug_transfer_state;
typedef struct { bool active, parser_started; uint16_t handle; uint32_t cursor,crc,expected,started; bool verify; ug_wav_parser parser; ug_mod_parser mod_parser; } ug_sealing_state;
/* Three SRAM snapshots: published, held by core0, and writer's spare.
 * Ownership is exchanged in one atomic word. No PSRAM or wait for core1
 * is possible in the ISA latch/read paths. */
typedef struct {
    uint8_t summary[64], voice[UG_LANES][20], fxrec[UG_LANES][16];
} ug_snapshot;
typedef struct {
    uint16_t handle;
    uint8_t note,volume,fine,priority,first,last,loop;
    uint32_t loop_start,loop_end;
} ug_legacy_sample;
typedef struct {
    uint16_t module,pending,next_fx;
    uint8_t selected,last_fx,pending_id,kind,sign,stream_error;
    uint8_t post_op,post[3],post_used,post_need;
    uint8_t reply[4],reply_used,reply_size;
    bool loading,closing,s3m;
    uint16_t buffered;
    uint32_t crc,cursor;
    uint8_t buffer[256];
} ug_legacy_state;

struct ug_storage_state {
    ug_store_t store;
    ug_mixer mixer;
    ug_stream stream;
    uint16_t stream_handle;
    bool stream_closing;
    int16_t stream_samples[256];
    bool mixer_ready, audio_available;
    ug_instance foreground, fx[UG_LANES];
    ug_instance legacy_fx[4];
    ug_lane hidden_music[8];
    ug_tracker tracker;
    bool legacy_automatic;
    unsigned legacy_ticks;
    uint8_t legacy_f00;
    uint16_t legacy_relooper;
    ug_mod_info pending_mod_info, seal_mod_info;
    struct { uint32_t offset,size; } mod_object;
    struct { uint32_t offset,size; } s3m_object;
    ug_s3m_info pending_s3m_info;
    ug_s3m_parser s3m_parser;
    bool s3m_writing;
    uint32_t mod_lane_trigger[UG_MOD_CHANNELS];
    ug_instance pending_foreground, pending_fx[UG_LANES];
    ug_audio_event events[UG_AUDIO_EVENTS];
    unsigned event_count;
    unsigned audio_active;
    unsigned playback_busy;
    uint16_t next_play_id, next_fx_id;
    uint8_t music_master, fx_master, music_gain, fx_gain;
    uint8_t main_volume;
    ug_memory_job_t job;
    ug_psram_t *ps;
    uint8_t memory_error, audio_error;
    bool running, full_after_probe, gs_job;
    uint32_t probe_tested, job_started;
    unsigned busy;
    uint32_t ug_counters[16];
    ug_transfer_state transfer;
    ug_sealing_state sealing;
    uint32_t ug_seal_elapsed_us, ug_service_max_us, ug_spi_slice_max_us;
    ug_snapshot snapshots[3];
    unsigned snap_owners;
    uint32_t snap_seq;
    uint64_t output_frames;
    uint32_t last_frames, last_underruns;
    ug_legacy_sample legacy_samples[61];
    ug_legacy_state legacy_gs;
    ug_mod_info legacy_mod_info;
    ug_mod_parser legacy_mod_parser;
    unsigned legacy_busy;
    /* the media player (ug_media.inc) */
    ug_stream packed;            /* compressed bytes from the host */
    uint16_t packed_handle;
    ug_stream *feed;             /* the ring STREAM_FEED fills: stream or packed */
    uint16_t media_handle;       /* PCM ring + scratch of the media player */
    uint16_t media_play_id;
    uint32_t media_scratch;
};

#define store (ug_current->storage->store)
#define mixer (ug_current->storage->mixer)
#define stream (ug_current->storage->stream)
#define stream_handle (ug_current->storage->stream_handle)
#define stream_closing (ug_current->storage->stream_closing)
#define stream_samples (ug_current->storage->stream_samples)
#define mixer_ready (ug_current->storage->mixer_ready)
#define audio_available (ug_current->storage->audio_available)
#define foreground (ug_current->storage->foreground)
#define fx (ug_current->storage->fx)
#define legacy_fx (ug_current->storage->legacy_fx)
#define hidden_music (ug_current->storage->hidden_music)
#define tracker (ug_current->storage->tracker)
#define legacy_automatic (ug_current->storage->legacy_automatic)
#define legacy_ticks (ug_current->storage->legacy_ticks)
#define legacy_f00 (ug_current->storage->legacy_f00)
#define legacy_relooper (ug_current->storage->legacy_relooper)
#define pending_mod_info (ug_current->storage->pending_mod_info)
#define seal_mod_info (ug_current->storage->seal_mod_info)
#define mod_object (ug_current->storage->mod_object)
#define s3m_object (ug_current->storage->s3m_object)
#define pending_s3m_info (ug_current->storage->pending_s3m_info)
#define s3m_parser (ug_current->storage->s3m_parser)
#define s3m_writing (ug_current->storage->s3m_writing)
#define mod_lane_trigger (ug_current->storage->mod_lane_trigger)
#define pending_foreground (ug_current->storage->pending_foreground)
#define pending_fx (ug_current->storage->pending_fx)
#define events (ug_current->storage->events)
#define event_count (ug_current->storage->event_count)
#define audio_active (ug_current->storage->audio_active)
#define playback_busy (ug_current->storage->playback_busy)
#define next_play_id (ug_current->storage->next_play_id)
#define next_fx_id (ug_current->storage->next_fx_id)
#define music_master (ug_current->storage->music_master)
#define fx_master (ug_current->storage->fx_master)
#define music_gain (ug_current->storage->music_gain)
#define fx_gain (ug_current->storage->fx_gain)
#define main_volume (ug_current->storage->main_volume)
#define job (ug_current->storage->job)
#define ps (ug_current->storage->ps)
#define memory_error (ug_current->storage->memory_error)
#define audio_error (ug_current->storage->audio_error)
#define running (ug_current->storage->running)
#define full_after_probe (ug_current->storage->full_after_probe)
#define gs_job (ug_current->storage->gs_job)
#define probe_tested (ug_current->storage->probe_tested)
#define job_started (ug_current->storage->job_started)
#define busy (ug_current->storage->busy)
#define ug_counters (ug_current->storage->ug_counters)
#define transfer (ug_current->storage->transfer)
#define sealing (ug_current->storage->sealing)
#define ug_seal_elapsed_us (ug_current->storage->ug_seal_elapsed_us)
#define ug_service_max_us (ug_current->storage->ug_service_max_us)
#define ug_spi_slice_max_us (ug_current->storage->ug_spi_slice_max_us)
#define snapshots (ug_current->storage->snapshots)
#define snap_owners (ug_current->storage->snap_owners)
#define snap_seq (ug_current->storage->snap_seq)
#define output_frames (ug_current->storage->output_frames)
#define last_frames (ug_current->storage->last_frames)
#define last_underruns (ug_current->storage->last_underruns)
#define legacy_samples (ug_current->storage->legacy_samples)
#define legacy_gs (ug_current->storage->legacy_gs)
#define legacy_mod_info (ug_current->storage->legacy_mod_info)
#define legacy_mod_parser (ug_current->storage->legacy_mod_parser)
#define legacy_busy (ug_current->storage->legacy_busy)
#define packed (ug_current->storage->packed)
#define packed_handle (ug_current->storage->packed_handle)
#define feed (ug_current->storage->feed)
#define media_handle (ug_current->storage->media_handle)
#define media_play_id (ug_current->storage->media_play_id)
#define media_scratch (ug_current->storage->media_scratch)
