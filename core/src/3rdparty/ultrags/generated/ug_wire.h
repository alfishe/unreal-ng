/* SPDX-License-Identifier: GPL-2.0-or-later
 * Derived from tools/ultrags/wire-schema.json of the upstream tree (see ../VENDORED.md), with the same
 * output as its generator tools/ultrags/gen-wire.mjs for the C header.
 * Ultra GS EXT wire protocol per ultra-gs.md v1.8. DO NOT EDIT. */
#ifndef UG_WIRE_H
#define UG_WIRE_H

#include <stdint.h>

#ifdef __cplusplus
#define UG_STATIC_ASSERT static_assert
#else
#define UG_STATIC_ASSERT _Static_assert
#endif

/* limits */
#define UG_MEDIA_FEATURE 0x4000
#define UG_MEDIA_VERSION 1
#define UG_MEDIA_UNITS 5
#define UG_MEDIA_PATH_MAX 0xFF
#define UG_MEDIA_FEED_MIN 0x8000
#define UG_OP_MEDIA_MS 0x3A98
#define UG_ADLIB_OPL2_FEATURE 0x2000
#define UG_MOD_F00_POLICY_FEATURE 0x1000
#define UG_MOD_LOOP 1
#define UG_MOD_IGNORE_F00 2
#define UG_MOD_PAUSE_F00 4
#define UG_STREAM_FEATURE 0x800
#define UG_STREAM_LOW_DEFAULT 0x20000
#define UG_STREAM_PREFILL_DEFAULT 0x40000
#define UG_STREAM_BUFFER_DEFAULT 0x80000
#define UG_MAX_PAYLOAD 0x80
#define UG_MAX_BLOCK 0x400
#define UG_MAX_OBJECTS 0x80
#define UG_MAX_HANDLE_ISSUES 0xFFFF
#define UG_QUEUE_MAX 0x20
#define UG_SNAPSHOT_SIZE 0x40
#define UG_SNAP_INDEX_MAX 0x3F
#define UG_MOD_CHANNELS_4 4
#define UG_MOD_CHANNELS_8 8
#define UG_PCM_RATE_MIN 0x1F40
#define UG_PCM_RATE_MAX 0xBB80
#define UG_FRAME_RX_MS 0x3E8
#define UG_GRANT_IDLE_MS 0x1388
#define UG_OP_CMD_MS 0x3E8
#define UG_OP_TRANSFER_MS 0x7D0
#define UG_OP_SEAL_MS 0x7530
#define UG_OP_MODE_MS 0x2710
#define UG_OP_MEMTEST_MS 0x1D4C0

/* mode/api */
#define UG_ULTRAGS_MODE_ID 8
#define UG_API_MAJOR 1
#define UG_API_MINOR 0
#define UG_INFO_MAGIC 0x31534755
#define UG_RESET_STORE_KEY 0x55475253
#define UG_CATALOG_MAGIC 0x46434755
#define UG_DEFAULT_BASE 0x2A0
#define UG_DEFAULT_ALIAS 0xFFFF
#define UG_GS_ALIAS_DATA 0xB3
#define UG_GS_ALIAS_CMD 0xBB
#define UG_GS_STATUS_IDLE 0x7E
#define UG_VOICE_AUTO 0xFFFF
#define UG_INFO_LAYOUT 0x31534C56

/* X_STATUS bit masks */
#define UG_XS_READY 1
#define UG_XS_BUSY 2
#define UG_XS_REPLY 4
#define UG_XS_WRITE_GRANT 8
#define UG_XS_READ_GRANT 0x10
#define UG_XS_XERR 0x20
#define UG_XS_GSERR 0x40
#define UG_XS_AUDIO 0x80

/* X_CONTROL values */
#define UG_XC_TRANSPORT_RESET 0xA0
#define UG_XC_TRANSFER_CANCEL 0xA1
#define UG_XC_CLEAR_ERRORS 0xA2
#define UG_XC_SNAP_LATCH 0xA3

/* transport field values */
#define UG_TRANSPORT_BULK_FAST 0
#define UG_TRANSPORT_GS_FAST 1
#define UG_TRANSPORT_BULK_VERIFIED 0x80
#define UG_TRANSPORT_GS_VERIFIED 0x81

/* error/status codes (response byte 0, X_ERROR, GS_ERROR mapping) */
#define UG_ERR_OK 0
#define UG_ERR_BAD_OPCODE 1
#define UG_ERR_BAD_ARGUMENT 2
#define UG_ERR_LENGTH 3
#define UG_ERR_CRC 4
#define UG_ERR_BUSY 5
#define UG_ERR_STATE 6
#define UG_ERR_HANDLE 7
#define UG_ERR_RANGE 8
#define UG_ERR_NO_MEMORY 9
#define UG_ERR_NO_HANDLES 0xA
#define UG_ERR_FORMAT 0xB
#define UG_ERR_NO_VOICE 0xC
#define UG_ERR_TIMEOUT 0xD
#define UG_ERR_OVERFLOW 0xE
#define UG_ERR_UNDERFLOW 0xF
#define UG_ERR_SHORT_TRANSFER 0x10
#define UG_ERR_PSRAM 0x11
#define UG_ERR_PINNED 0x12
#define UG_ERR_UNSUPPORTED_MEMORY 0x13
#define UG_ERR_BAD_REGISTER 0x14
#define UG_ERR_CANCELLED 0x15
#define UG_ERR_INTERNAL 0x16
#define UG_ERR_MEDIA 0x17

/* object kinds / states */
#define UG_KIND_BLOB 0
#define UG_KIND_RAW_PCM 1
#define UG_KIND_WAV_PCM 2
#define UG_KIND_MOD 3
#define UG_KIND_PCM_STREAM 4
#define UG_KIND_S3M 5
#define UG_KIND_MEDIA_STREAM 6
#define UG_STATE_UPLOADING 0
#define UG_STATE_READY 1
#define UG_STATE_INVALID 2

/* register offsets within BASE window */
#define UG_REG_BULK_DATA 0
#define UG_REG_X_STATUS 1
#define UG_REG_X_CONTROL 2
#define UG_REG_X_REQUEST 3
#define UG_REG_SNAP_INDEX 4
#define UG_REG_SNAP_DATA 5
#define UG_REG_X_ERROR 6
#define UG_REG_GS_ERROR 7
#define UG_REG_API_MAJOR 8
#define UG_REG_API_MINOR 9
#define UG_REG_RSVD_0A 0xA
#define UG_REG_GS_DATA 0x13
#define UG_REG_RSVD_14 0x14
#define UG_REG_GS_CMDSTAT 0x1B
#define UG_REG_RSVD_1C 0x1C

/* config ports/selectors (shared PicoGUS protocol4) */
#define UG_CFG_CONTROL 0x1D0
#define UG_CFG_DATA_LOW 0x1D1
#define UG_CFG_DATA_HIGH 0x1D2
#define UG_CFG_UNLOCK 0xCC
#define UG_CFG_PROTOCOL_VER 4
#define UG_CFG_MAGIC_BYTE 0xDD
#define UG_CFG_SEL_MAGIC 0
#define UG_CFG_SEL_PROTOCOL 1
#define UG_CFG_SEL_FWSTRING 2
#define UG_CFG_SEL_BOOTMODE 3
#define UG_CFG_SEL_UG_BASE 0x76
#define UG_CFG_SEL_UG_ALIAS 0x77
#define UG_CFG_SEL_UG_CFG_RESULT 0x78
#define UG_CFG_SEL_UG_GS_ALIASES 0x79
#define UG_CFG_SEL_FW_CATALOG 0xE3
#define UG_CFG_SEL_FW_ACTIVE 0xE4
#define UG_CFG_SEL_FW_BOOT_RESULT 0xE5

/* EXT opcodes */
#define UG_OP_MEDIA_INFO 0x60
#define UG_OP_MEDIA_VOLUME 0x61
#define UG_OP_MEDIA_PATH 0x62
#define UG_OP_MEDIA_DIR 0x63
#define UG_OP_MEDIA_OPEN 0x64
#define UG_OP_MEDIA_PLAY 0x65
#define UG_OP_MEDIA_SEEK 0x66
#define UG_OP_MEDIA_STATE 0x67
#define UG_OP_MEDIA_TEXT 0x68
#define UG_OP_MEDIA_LOAD 0x69
#define UG_OP_MEDIA_CLOSE 0x6A
#define UG_OP_MEDIA_FEED 0x6B
#define UG_OP_MEDIA_STATS 0x6C
#define UG_OP_STREAM_CLOSE 0x49
#define UG_OP_STREAM_EOF 0x48
#define UG_OP_STREAM_FEED 0x47
#define UG_OP_STREAM_START 0x46
#define UG_OP_STREAM_STATE 0x45
#define UG_OP_STREAM_CREATE 0x44
#define UG_OP_INFO 0
#define UG_OP_CAPS 1
#define UG_OP_MEM_INFO 2
#define UG_OP_STATS 3
#define UG_OP_CLEAR_STATS 4
#define UG_OP_MEM_TEST 5
#define UG_OP_RESET_STORE 6
#define UG_OP_ALLOC 0x10
#define UG_OP_FREE 0x11
#define UG_OP_OBJECT_INFO 0x12
#define UG_OP_SEAL 0x13
#define UG_OP_PCM_CONFIG 0x14
#define UG_OP_OBJECT_ENUM 0x15
#define UG_OP_LEGACY_INFO 0x16
#define UG_OP_WRITE_BEGIN 0x20
#define UG_OP_WRITE_END 0x21
#define UG_OP_READ_BEGIN 0x22
#define UG_OP_READ_END 0x23
#define UG_OP_TRANSFER_CANCEL 0x24
#define UG_OP_PLAY_PCM 0x30
#define UG_OP_PLAY_MOD 0x31
#define UG_OP_CONTROL 0x32
#define UG_OP_SEEK_MOD 0x33
#define UG_OP_SET_MIX 0x34
#define UG_OP_SET_TEMPO 0x35
#define UG_OP_PLAY_FX 0x36
#define UG_OP_STOP_FX 0x37
#define UG_OP_SET_PAN 0x38
#define UG_OP_CONTROL_FX 0x39
#define UG_OP_QUEUE_CLEAR 0x40
#define UG_OP_QUEUE_ADD 0x41
#define UG_OP_QUEUE_PLAY 0x42
#define UG_OP_QUEUE_INFO 0x43
#define UG_OP_SNAPSHOT 0x50
#define UG_OP_FX_STATUS 0x51
#define UG_OP_VOICE_STATUS 0x52

/* GS (legacy profile) commands */
#define UG_GS_GS_RESET_FLAGS 0
#define UG_GS_GS_NOP 8
#define UG_GS_GS_POOL_SIZE 0x20
#define UG_GS_GS_POOL_FREE 0x21
#define UG_GS_GS_POOL_PAGES 0x23
#define UG_GS_GS_MUSIC_MASTER 0x2A
#define UG_GS_GS_FX_MASTER 0x2B
#define UG_GS_GS_SELECT_FX 0x2E
#define UG_GS_GS_LOAD_MODULE 0x30
#define UG_GS_GS_PLAY_MODULE 0x31
#define UG_GS_GS_PAUSE_MODULE 0x32
#define UG_GS_GS_RESUME_MODULE 0x33
#define UG_GS_GS_MUSIC_GAIN 0x35
#define UG_GS_GS_OUT_FF 0x36
#define UG_GS_GS_FREE_LEGACY 0x37
#define UG_GS_GS_LOAD_FX 0x38
#define UG_GS_GS_PLAY_FX_SEEK 0x39
#define UG_GS_GS_STOP_FX_MASK 0x3A
#define UG_GS_GS_FX_GAIN 0x3D
#define UG_GS_GS_LOAD_FX_SIGNED 0x3E
#define UG_GS_GS_FX_NOTE 0x40
#define UG_GS_GS_FX_VOLUME 0x41
#define UG_GS_GS_FX_FINETUNE 0x42
#define UG_GS_GS_FX_PRIORITY 0x45
#define UG_GS_GS_SEEK_FIRST 0x46
#define UG_GS_GS_SEEK_LAST 0x47
#define UG_GS_GS_LOOP_START 0x48
#define UG_GS_GS_LOOP_END 0x49
#define UG_GS_GS_ORDER 0x60
#define UG_GS_GS_ROW 0x61
#define UG_GS_GS_ORDER_ROW 0x62
#define UG_GS_GS_NOTES 0x63
#define UG_GS_GS_VOLUMES 0x64
#define UG_GS_GS_SEEK_ORDER 0x65
#define UG_GS_GS_SPEED_BPM 0x66
#define UG_GS_GS_SPEED 0x67
#define UG_GS_GS_BPM 0x68
#define UG_GS_GS_EXTRA_TICK 0x69
#define UG_GS_GS_F00_MODE 0x6A
#define UG_GS_GS_RELOOPER 0x6B
#define UG_GS_GS_FX_CH0 0x80
#define UG_GS_GS_FX_CH_NOTE 0x88
#define UG_GS_GS_FX_CH_VOL 0x90
#define UG_GS_GS_FX_CH_NV 0x98
#define UG_GS_GS_SET_NOTE 0xA0
#define UG_GS_GS_SET_VOL 0xA8
#define UG_GS_GS_EXT_D0 0xD0
#define UG_GS_GS_EXT_D1 0xD1
#define UG_GS_GS_LOAD_CLOSE 0xD2
#define UG_GS_GS_READ_ERROR 0xF0
#define UG_GS_GS_WARM_RESET 0xF3
#define UG_GS_GS_COLD_RESET 0xF4
#define UG_GS_GS_BUSY_ON 0xF5
#define UG_GS_GS_BUSY_OFF 0xF6

/* CRC-32/ISO-HDLC parameters */
#define UG_CRC_POLY 0xEDB88320
#define UG_CRC_INIT 0xFFFFFFFF
#define UG_CRC_XOROUT 0xFFFFFFFF
#define UG_FRAME_CRC_BIT 0x80
#define UG_MAX_FRAME 0x86

/* per-opcode payload lengths: _LEN=FAST, _VLEN=VERIFIED */
#define UG_OP_MEDIA_INFO_REQ_LEN 0
#define UG_OP_MEDIA_INFO_RESP_LEN 0x12
#define UG_OP_MEDIA_VOLUME_REQ_LEN 1
#define UG_OP_MEDIA_VOLUME_RESP_LEN 0x28
#define UG_OP_MEDIA_PATH_REQ_LEN 1
#define UG_OP_MEDIA_PATH_RESP_LEN 1
#define UG_OP_MEDIA_DIR_REQ_LEN 3
#define UG_OP_MEDIA_DIR_RESP_LEN 4
#define UG_OP_MEDIA_OPEN_REQ_LEN 2
#define UG_OP_MEDIA_OPEN_RESP_LEN 0x18
#define UG_OP_MEDIA_PLAY_REQ_LEN 4
#define UG_OP_MEDIA_PLAY_RESP_LEN 2
#define UG_OP_MEDIA_SEEK_REQ_LEN 4
#define UG_OP_MEDIA_SEEK_RESP_LEN 0
#define UG_OP_MEDIA_STATE_REQ_LEN 0
#define UG_OP_MEDIA_STATE_RESP_LEN 0x30
#define UG_OP_MEDIA_TEXT_REQ_LEN 2
#define UG_OP_MEDIA_TEXT_RESP_LEN 1
#define UG_OP_MEDIA_LOAD_REQ_LEN 2
#define UG_OP_MEDIA_LOAD_RESP_LEN 6
#define UG_OP_MEDIA_CLOSE_REQ_LEN 0
#define UG_OP_MEDIA_CLOSE_RESP_LEN 0
#define UG_OP_MEDIA_FEED_REQ_LEN 4
#define UG_OP_MEDIA_FEED_RESP_LEN 2
#define UG_OP_MEDIA_STATS_REQ_LEN 0
#define UG_OP_MEDIA_STATS_RESP_LEN 0x30
#define UG_OP_STREAM_CLOSE_REQ_LEN 2
#define UG_OP_STREAM_CLOSE_RESP_LEN 0
#define UG_OP_STREAM_EOF_REQ_LEN 2
#define UG_OP_STREAM_EOF_RESP_LEN 0
#define UG_OP_STREAM_FEED_REQ_LEN 9
#define UG_OP_STREAM_FEED_REQ_VLEN 0xD
#define UG_OP_STREAM_FEED_RESP_LEN 0xC
#define UG_OP_STREAM_START_REQ_LEN 4
#define UG_OP_STREAM_START_RESP_LEN 2
#define UG_OP_STREAM_STATE_REQ_LEN 2
#define UG_OP_STREAM_STATE_RESP_LEN 0x46
#define UG_OP_STREAM_CREATE_REQ_LEN 0x14
#define UG_OP_STREAM_CREATE_RESP_LEN 2
#define UG_OP_INFO_REQ_LEN 0
#define UG_OP_INFO_RESP_LEN 0x28
#define UG_OP_CAPS_REQ_LEN 0
#define UG_OP_CAPS_RESP_LEN 0x2C
#define UG_OP_MEM_INFO_REQ_LEN 0
#define UG_OP_MEM_INFO_RESP_LEN 0x14
#define UG_OP_STATS_REQ_LEN 0
#define UG_OP_STATS_RESP_LEN 0x40
#define UG_OP_CLEAR_STATS_REQ_LEN 0
#define UG_OP_CLEAR_STATS_RESP_LEN 0
#define UG_OP_MEM_TEST_REQ_LEN 1
#define UG_OP_MEM_TEST_RESP_LEN 0xE
#define UG_OP_RESET_STORE_REQ_LEN 5
#define UG_OP_RESET_STORE_RESP_LEN 8
#define UG_OP_ALLOC_REQ_LEN 5
#define UG_OP_ALLOC_RESP_LEN 6
#define UG_OP_FREE_REQ_LEN 2
#define UG_OP_FREE_RESP_LEN 0
#define UG_OP_OBJECT_INFO_REQ_LEN 2
#define UG_OP_OBJECT_INFO_RESP_LEN 0x26
#define UG_OP_SEAL_REQ_LEN 7
#define UG_OP_SEAL_RESP_LEN 4
#define UG_OP_PCM_CONFIG_REQ_LEN 0x1A
#define UG_OP_PCM_CONFIG_RESP_LEN 0
#define UG_OP_OBJECT_ENUM_REQ_LEN 2
#define UG_OP_OBJECT_ENUM_RESP_LEN 2
#define UG_OP_LEGACY_INFO_REQ_LEN 0
#define UG_OP_LEGACY_INFO_RESP_LEN 0xA
#define UG_OP_WRITE_BEGIN_REQ_LEN 9
#define UG_OP_WRITE_BEGIN_REQ_VLEN 0xD
#define UG_OP_WRITE_BEGIN_RESP_LEN 4
#define UG_OP_WRITE_END_REQ_LEN 4
#define UG_OP_WRITE_END_RESP_LEN 0
#define UG_OP_READ_BEGIN_REQ_LEN 9
#define UG_OP_READ_BEGIN_RESP_LEN 4
#define UG_OP_READ_BEGIN_RESP_VLEN 8
#define UG_OP_READ_END_REQ_LEN 4
#define UG_OP_READ_END_REQ_VLEN 8
#define UG_OP_READ_END_RESP_LEN 0
#define UG_OP_TRANSFER_CANCEL_REQ_LEN 4
#define UG_OP_TRANSFER_CANCEL_RESP_LEN 0
#define UG_OP_PLAY_PCM_REQ_LEN 6
#define UG_OP_PLAY_PCM_RESP_LEN 2
#define UG_OP_PLAY_MOD_REQ_LEN 3
#define UG_OP_PLAY_MOD_RESP_LEN 2
#define UG_OP_CONTROL_REQ_LEN 3
#define UG_OP_CONTROL_RESP_LEN 0
#define UG_OP_SEEK_MOD_REQ_LEN 5
#define UG_OP_SEEK_MOD_RESP_LEN 0
#define UG_OP_SET_MIX_REQ_LEN 4
#define UG_OP_SET_MIX_RESP_LEN 0
#define UG_OP_SET_TEMPO_REQ_LEN 2
#define UG_OP_SET_TEMPO_RESP_LEN 0
#define UG_OP_PLAY_FX_REQ_LEN 8
#define UG_OP_PLAY_FX_RESP_LEN 4
#define UG_OP_STOP_FX_REQ_LEN 2
#define UG_OP_STOP_FX_RESP_LEN 0
#define UG_OP_SET_PAN_REQ_LEN 3
#define UG_OP_SET_PAN_RESP_LEN 0
#define UG_OP_CONTROL_FX_REQ_LEN 3
#define UG_OP_CONTROL_FX_RESP_LEN 0
#define UG_OP_QUEUE_CLEAR_REQ_LEN 0
#define UG_OP_QUEUE_CLEAR_RESP_LEN 0
#define UG_OP_QUEUE_ADD_REQ_LEN 6
#define UG_OP_QUEUE_ADD_RESP_LEN 1
#define UG_OP_QUEUE_PLAY_REQ_LEN 2
#define UG_OP_QUEUE_PLAY_RESP_LEN 2
#define UG_OP_QUEUE_INFO_REQ_LEN 1
#define UG_OP_QUEUE_INFO_RESP_LEN 8
#define UG_OP_SNAPSHOT_REQ_LEN 0
#define UG_OP_SNAPSHOT_RESP_LEN 0x40
#define UG_OP_FX_STATUS_REQ_LEN 0x10
#define UG_OP_FX_STATUS_RESP_LEN 0x14
#define UG_OP_VOICE_STATUS_REQ_LEN 0x10
#define UG_OP_VOICE_STATUS_RESP_LEN 0x14

/* payload struct offsets/sizes (packed, LE) */
#pragma pack(push,1)

#define UG_STREAM_CREATE_REQ_LEN 0x14
typedef struct {
#define UG_STREAM_CREATE_REQ_RATE_OFF 0
    uint32_t rate;
#define UG_STREAM_CREATE_REQ_CHANNELS_OFF 4
    uint8_t channels;
#define UG_STREAM_CREATE_REQ_BITS_OFF 5
    uint8_t bits;
#define UG_STREAM_CREATE_REQ_SAMPLE_FORMAT_OFF 6
    uint8_t sample_format;
#define UG_STREAM_CREATE_REQ_RESERVED_OFF 7
    uint8_t reserved;
#define UG_STREAM_CREATE_REQ_BUFFER_OFF 8
    uint32_t buffer;
#define UG_STREAM_CREATE_REQ_PREFILL_OFF 0xC
    uint32_t prefill;
#define UG_STREAM_CREATE_REQ_LOW_OFF 0x10
    uint32_t low;
} ug_stream_create_req_t;
UG_STATIC_ASSERT(sizeof(ug_stream_create_req_t) == 20, "ug_stream_create_req_t size");

#define UG_STREAM_STATE_LEN 0x46
typedef struct {
#define UG_STREAM_STATE_HANDLE_OFF 0
    uint16_t handle;
#define UG_STREAM_STATE_STATE_OFF 2
    uint8_t state;
#define UG_STREAM_STATE_FLAGS_OFF 3
    uint8_t flags;
#define UG_STREAM_STATE_BUFFER_OFF 4
    uint32_t buffer;
#define UG_STREAM_STATE_PREFILL_OFF 8
    uint32_t prefill;
#define UG_STREAM_STATE_LOW_OFF 0xC
    uint32_t low;
#define UG_STREAM_STATE_FILL_OFF 0x10
    uint32_t fill;
#define UG_STREAM_STATE_FREE_OFF 0x14
    uint32_t free;
#define UG_STREAM_STATE_PUBLISHED_OFF 0x18
    uint64_t published;
#define UG_STREAM_STATE_CONSUMED_OFF 0x20
    uint64_t consumed;
#define UG_STREAM_STATE_NEXT_SEQUENCE_OFF 0x28
    uint32_t next_sequence;
#define UG_STREAM_STATE_UNDERRUNS_OFF 0x2C
    uint32_t underruns;
#define UG_STREAM_STATE_RATE_OFF 0x30
    uint32_t rate;
#define UG_STREAM_STATE_PLAY_ID_OFF 0x34
    uint16_t play_id;
#define UG_STREAM_STATE_CHANNELS_OFF 0x36
    uint8_t channels;
#define UG_STREAM_STATE_BITS_OFF 0x37
    uint8_t bits;
#define UG_STREAM_STATE_ERROR_OFF 0x38
    uint8_t error;
#define UG_STREAM_STATE_RESERVED_OFF 0x39
    uint8_t reserved;
#define UG_STREAM_STATE_FRACTION_OFF 0x3A
    uint32_t fraction;
#define UG_STREAM_STATE_POSITION_OFF 0x3E
    uint64_t position;
} ug_stream_state_t;
UG_STATIC_ASSERT(sizeof(ug_stream_state_t) == 70, "ug_stream_state_t size");

#define UG_STREAM_FEED_REQ_LEN 9
#define UG_STREAM_FEED_REQ_VLEN 0xD
typedef struct {
#define UG_STREAM_FEED_REQ_HANDLE_OFF 0
    uint16_t handle;
#define UG_STREAM_FEED_REQ_SEQUENCE_OFF 2
    uint32_t sequence;
#define UG_STREAM_FEED_REQ_LENGTH_OFF 6
    uint16_t length;
#define UG_STREAM_FEED_REQ_TRANSPORT_OFF 8
    uint8_t transport;
#define UG_STREAM_FEED_REQ_CRC_OFF 9
    uint32_t crc;
} ug_stream_feed_req_t;
UG_STATIC_ASSERT(sizeof(ug_stream_feed_req_t) == 13, "ug_stream_feed_req_t size");

#define UG_STREAM_FEED_RESP_LEN 0xC
typedef struct {
#define UG_STREAM_FEED_RESP_NEXT_SEQUENCE_OFF 0
    uint32_t next_sequence;
#define UG_STREAM_FEED_RESP_PUBLISHED_OFF 4
    uint64_t published;
} ug_stream_feed_resp_t;
UG_STATIC_ASSERT(sizeof(ug_stream_feed_resp_t) == 12, "ug_stream_feed_resp_t size");

#define UG_INFO_LEN 0x28
typedef struct {
#define UG_INFO_MAGIC_OFF 0
    uint8_t magic[4];
#define UG_INFO_API_MAJOR_OFF 4
    uint8_t api_major;
#define UG_INFO_API_MINOR_OFF 5
    uint8_t api_minor;
#define UG_INFO_MODE_OFF 6
    uint8_t mode;
#define UG_INFO_BOOT_STATE_OFF 7
    uint8_t boot_state;
#define UG_INFO_FW_VERSION_OFF 8
    uint32_t fw_version;
#define UG_INFO_SESSION_OFF 0xC
    uint64_t session;
#define UG_INFO_BUILD_ID_OFF 0x14
    uint8_t build_id[16];
#define UG_INFO_LAYOUT_OFF 0x24
    uint8_t layout[4];
} ug_info_t;
UG_STATIC_ASSERT(sizeof(ug_info_t) == 40, "ug_info_t size");

#define UG_CAPS_LEN 0x2C
typedef struct {
#define UG_CAPS_FEATURES_OFF 0
    uint32_t features;
#define UG_CAPS_FORMATS_OFF 4
    uint32_t formats;
#define UG_CAPS_OUTPUT_HZ_OFF 8
    uint32_t output_hz;
#define UG_CAPS_MAX_BLOCK_OFF 0xC
    uint16_t max_block;
#define UG_CAPS_MAX_PAYLOAD_OFF 0xE
    uint16_t max_payload;
#define UG_CAPS_OBJECTS_OFF 0x10
    uint16_t objects;
#define UG_CAPS_PLAYLIST_ENTRIES_OFF 0x12
    uint16_t playlist_entries;
#define UG_CAPS_TOTAL_VOICES_OFF 0x14
    uint16_t total_voices;
#define UG_CAPS_MUSIC_LIMIT_OFF 0x16
    uint16_t music_limit;
#define UG_CAPS_FX_LIMIT_OFF 0x18
    uint16_t fx_limit;
#define UG_CAPS_GS_PROFILE_OFF 0x1A
    uint8_t gs_profile;
#define UG_CAPS_POOL_KIND_OFF 0x1B
    uint8_t pool_kind;
#define UG_CAPS_BASE_OFF 0x1C
    uint16_t base;
#define UG_CAPS_ALIAS_OFF 0x1E
    uint16_t alias;
#define UG_CAPS_PCM_RATE_MIN_OFF 0x20
    uint32_t pcm_rate_min;
#define UG_CAPS_PCM_RATE_MAX_OFF 0x24
    uint32_t pcm_rate_max;
#define UG_CAPS_VOICE_RECORD_SIZE_OFF 0x28
    uint8_t voice_record_size;
#define UG_CAPS_FX_RECORD_SIZE_OFF 0x29
    uint8_t fx_record_size;
#define UG_CAPS_SNAPSHOT_SIZE_OFF 0x2A
    uint16_t snapshot_size;
} ug_caps_t;
UG_STATIC_ASSERT(sizeof(ug_caps_t) == 44, "ug_caps_t size");

#define UG_MEM_INFO_LEN 0x14
typedef struct {
#define UG_MEM_INFO_PHYSICAL_OFF 0
    uint32_t physical;
#define UG_MEM_INFO_POOL_OFF 4
    uint32_t pool;
#define UG_MEM_INFO_FREE_OFF 8
    uint32_t free;
#define UG_MEM_INFO_LARGEST_OFF 0xC
    uint32_t largest;
#define UG_MEM_INFO_OBJECTS_OFF 0x10
    uint16_t objects;
#define UG_MEM_INFO_LIMIT_OFF 0x12
    uint16_t limit;
} ug_mem_info_t;
UG_STATIC_ASSERT(sizeof(ug_mem_info_t) == 20, "ug_mem_info_t size");

#define UG_STATS_LEN 0x40
typedef struct {
#define UG_STATS_ISA_READS_OFF 0
    uint32_t isa_reads;
#define UG_STATS_ISA_WRITES_OFF 4
    uint32_t isa_writes;
#define UG_STATS_UPLOAD_BYTES_OFF 8
    uint32_t upload_bytes;
#define UG_STATS_DOWNLOAD_BYTES_OFF 0xC
    uint32_t download_bytes;
#define UG_STATS_WRITE_BLOCKS_OFF 0x10
    uint32_t write_blocks;
#define UG_STATS_READ_BLOCKS_OFF 0x14
    uint32_t read_blocks;
#define UG_STATS_CRC_ERRORS_OFF 0x18
    uint32_t crc_errors;
#define UG_STATS_PROTOCOL_ERRORS_OFF 0x1C
    uint32_t protocol_errors;
#define UG_STATS_TRANSFER_TIMEOUTS_OFF 0x20
    uint32_t transfer_timeouts;
#define UG_STATS_AUDIO_UNDERRUNS_OFF 0x24
    uint32_t audio_underruns;
#define UG_STATS_PSRAM_ERRORS_OFF 0x28
    uint32_t psram_errors;
#define UG_STATS_MAX_RENDER_US_OFF 0x2C
    uint32_t max_render_us;
#define UG_STATS_MAX_COMMAND_US_OFF 0x30
    uint32_t max_command_us;
#define UG_STATS_RX_HIGH_WATER_OFF 0x34
    uint32_t rx_high_water;
#define UG_STATS_TX_HIGH_WATER_OFF 0x38
    uint32_t tx_high_water;
#define UG_STATS_CLIP_SAMPLES_OFF 0x3C
    uint32_t clip_samples;
} ug_stats_t;
UG_STATIC_ASSERT(sizeof(ug_stats_t) == 64, "ug_stats_t size");

#define UG_MEM_TEST_RESP_LEN 0xE
typedef struct {
#define UG_MEM_TEST_RESP_TESTED_OFF 0
    uint32_t tested;
#define UG_MEM_TEST_RESP_FIRST_BAD_OFF 4
    uint32_t first_bad;
#define UG_MEM_TEST_RESP_EXPECTED_OFF 8
    uint8_t expected;
#define UG_MEM_TEST_RESP_ACTUAL_OFF 9
    uint8_t actual;
#define UG_MEM_TEST_RESP_ELAPSED_MS_OFF 0xA
    uint32_t elapsed_ms;
} ug_mem_test_resp_t;
UG_STATIC_ASSERT(sizeof(ug_mem_test_resp_t) == 14, "ug_mem_test_resp_t size");

#define UG_RESET_STORE_REQ_LEN 5
typedef struct {
#define UG_RESET_STORE_REQ_KEY_OFF 0
    uint32_t key;
#define UG_RESET_STORE_REQ_LEVEL_OFF 4
    uint8_t level;
} ug_reset_store_req_t;
UG_STATIC_ASSERT(sizeof(ug_reset_store_req_t) == 5, "ug_reset_store_req_t size");

#define UG_ALLOC_REQ_LEN 5
typedef struct {
#define UG_ALLOC_REQ_KIND_OFF 0
    uint8_t kind;
#define UG_ALLOC_REQ_SIZE_OFF 1
    uint32_t size;
} ug_alloc_req_t;
UG_STATIC_ASSERT(sizeof(ug_alloc_req_t) == 5, "ug_alloc_req_t size");

#define UG_ALLOC_RESP_LEN 6
typedef struct {
#define UG_ALLOC_RESP_HANDLE_OFF 0
    uint16_t handle;
#define UG_ALLOC_RESP_RESERVED_OFF 2
    uint32_t reserved;
} ug_alloc_resp_t;
UG_STATIC_ASSERT(sizeof(ug_alloc_resp_t) == 6, "ug_alloc_resp_t size");

#define UG_SEAL_REQ_LEN 7
typedef struct {
#define UG_SEAL_REQ_HANDLE_OFF 0
    uint16_t handle;
#define UG_SEAL_REQ_FLAGS_OFF 2
    uint8_t flags;
#define UG_SEAL_REQ_EXPECTED_CRC_OFF 3
    uint32_t expected_crc;
} ug_seal_req_t;
UG_STATIC_ASSERT(sizeof(ug_seal_req_t) == 7, "ug_seal_req_t size");

#define UG_SEAL_RESP_LEN 4
typedef struct {
#define UG_SEAL_RESP_ACTUAL_CRC_OFF 0
    uint32_t actual_crc;
} ug_seal_resp_t;
UG_STATIC_ASSERT(sizeof(ug_seal_resp_t) == 4, "ug_seal_resp_t size");

#define UG_OBJECT_INFO_LEN 0x26
typedef struct {
#define UG_OBJECT_INFO_HANDLE_OFF 0
    uint16_t handle;
#define UG_OBJECT_INFO_KIND_OFF 2
    uint8_t kind;
#define UG_OBJECT_INFO_STATE_OFF 3
    uint8_t state;
#define UG_OBJECT_INFO_PINS_OFF 4
    uint16_t pins;
#define UG_OBJECT_INFO_SIZE_OFF 6
    uint32_t size;
#define UG_OBJECT_INFO_UPLOADED_OFF 0xA
    uint32_t uploaded;
#define UG_OBJECT_INFO_CRC_OFF 0xE
    uint32_t crc;
#define UG_OBJECT_INFO_DATA_OFFSET_OFF 0x12
    uint32_t data_offset;
#define UG_OBJECT_INFO_DATA_LENGTH_OFF 0x16
    uint32_t data_length;
#define UG_OBJECT_INFO_RATE_OFF 0x1A
    uint32_t rate;
#define UG_OBJECT_INFO_FRAMES_OFF 0x1E
    uint32_t frames;
#define UG_OBJECT_INFO_CHANNELS_OFF 0x22
    uint8_t channels;
#define UG_OBJECT_INFO_BITS_OFF 0x23
    uint8_t bits;
#define UG_OBJECT_INFO_SAMPLE_FORMAT_OFF 0x24
    uint8_t sample_format;
#define UG_OBJECT_INFO_MOD_CHANNELS_OFF 0x25
    uint8_t mod_channels;
} ug_object_info_t;
UG_STATIC_ASSERT(sizeof(ug_object_info_t) == 38, "ug_object_info_t size");

#define UG_PCM_DESC_LEN 0x18
typedef struct {
#define UG_PCM_DESC_RATE_OFF 0
    uint32_t rate;
#define UG_PCM_DESC_CHANNELS_OFF 4
    uint8_t channels;
#define UG_PCM_DESC_BITS_OFF 5
    uint8_t bits;
#define UG_PCM_DESC_SAMPLE_FORMAT_OFF 6
    uint8_t sample_format;
#define UG_PCM_DESC_FLAGS_OFF 7
    uint8_t flags;
#define UG_PCM_DESC_DATA_OFFSET_OFF 8
    uint32_t data_offset;
#define UG_PCM_DESC_DATA_LENGTH_OFF 0xC
    uint32_t data_length;
#define UG_PCM_DESC_LOOP_START_OFF 0x10
    uint32_t loop_start;
#define UG_PCM_DESC_LOOP_END_OFF 0x14
    uint32_t loop_end;
} ug_pcm_desc_t;
UG_STATIC_ASSERT(sizeof(ug_pcm_desc_t) == 24, "ug_pcm_desc_t size");

#define UG_PCM_CONFIG_REQ_LEN 0x1A
typedef struct {
#define UG_PCM_CONFIG_REQ_HANDLE_OFF 0
    uint16_t handle;
#define UG_PCM_CONFIG_REQ_DESC_OFF 2
    ug_pcm_desc_t desc;
} ug_pcm_config_req_t;
UG_STATIC_ASSERT(sizeof(ug_pcm_config_req_t) == 26, "ug_pcm_config_req_t size");

#define UG_LEGACY_INFO_RESP_LEN 0xA
typedef struct {
#define UG_LEGACY_INFO_RESP_MODULE_OFF 0
    uint16_t module;
#define UG_LEGACY_INFO_RESP_FX_OFF 2
    uint16_t fx;
#define UG_LEGACY_INFO_RESP_PENDING_OFF 4
    uint16_t pending;
#define UG_LEGACY_INFO_RESP_UPLOADED_OFF 6
    uint32_t uploaded;
} ug_legacy_info_resp_t;
UG_STATIC_ASSERT(sizeof(ug_legacy_info_resp_t) == 10, "ug_legacy_info_resp_t size");

#define UG_WRITE_BEGIN_REQ_LEN 9
#define UG_WRITE_BEGIN_REQ_VLEN 0xD
typedef struct {
#define UG_WRITE_BEGIN_REQ_HANDLE_OFF 0
    uint16_t handle;
#define UG_WRITE_BEGIN_REQ_OFFSET_OFF 2
    uint32_t offset;
#define UG_WRITE_BEGIN_REQ_LENGTH_OFF 6
    uint16_t length;
#define UG_WRITE_BEGIN_REQ_TRANSPORT_OFF 8
    uint8_t transport;
#define UG_WRITE_BEGIN_REQ_CRC_OFF 9
    uint32_t crc;
} ug_write_begin_req_t;
UG_STATIC_ASSERT(sizeof(ug_write_begin_req_t) == 13, "ug_write_begin_req_t size");

#define UG_READ_BEGIN_REQ_LEN 9
typedef struct {
#define UG_READ_BEGIN_REQ_HANDLE_OFF 0
    uint16_t handle;
#define UG_READ_BEGIN_REQ_OFFSET_OFF 2
    uint32_t offset;
#define UG_READ_BEGIN_REQ_LENGTH_OFF 6
    uint16_t length;
#define UG_READ_BEGIN_REQ_TRANSPORT_OFF 8
    uint8_t transport;
} ug_read_begin_req_t;
UG_STATIC_ASSERT(sizeof(ug_read_begin_req_t) == 9, "ug_read_begin_req_t size");

#define UG_WRITE_BEGIN_RESP_LEN 4
typedef struct {
#define UG_WRITE_BEGIN_RESP_TRANSFER_OFF 0
    uint32_t transfer;
} ug_write_begin_resp_t;
UG_STATIC_ASSERT(sizeof(ug_write_begin_resp_t) == 4, "ug_write_begin_resp_t size");

#define UG_READ_BEGIN_RESP_LEN 4
#define UG_READ_BEGIN_RESP_VLEN 8
typedef struct {
#define UG_READ_BEGIN_RESP_TRANSFER_OFF 0
    uint32_t transfer;
#define UG_READ_BEGIN_RESP_CRC_OFF 4
    uint32_t crc;
} ug_read_begin_resp_t;
UG_STATIC_ASSERT(sizeof(ug_read_begin_resp_t) == 8, "ug_read_begin_resp_t size");

#define UG_WRITE_END_REQ_LEN 4
typedef struct {
#define UG_WRITE_END_REQ_TRANSFER_OFF 0
    uint32_t transfer;
} ug_write_end_req_t;
UG_STATIC_ASSERT(sizeof(ug_write_end_req_t) == 4, "ug_write_end_req_t size");

#define UG_READ_END_REQ_LEN 4
#define UG_READ_END_REQ_VLEN 8
typedef struct {
#define UG_READ_END_REQ_TRANSFER_OFF 0
    uint32_t transfer;
#define UG_READ_END_REQ_HOST_CRC_OFF 4
    uint32_t host_crc;
} ug_read_end_req_t;
UG_STATIC_ASSERT(sizeof(ug_read_end_req_t) == 8, "ug_read_end_req_t size");

#define UG_PLAY_PCM_REQ_LEN 6
typedef struct {
#define UG_PLAY_PCM_REQ_HANDLE_OFF 0
    uint16_t handle;
#define UG_PLAY_PCM_REQ_REPEATS_OFF 2
    uint16_t repeats;
#define UG_PLAY_PCM_REQ_GAIN_OFF 4
    uint8_t gain;
#define UG_PLAY_PCM_REQ_PAN_OFF 5
    uint8_t pan;
} ug_play_pcm_req_t;
UG_STATIC_ASSERT(sizeof(ug_play_pcm_req_t) == 6, "ug_play_pcm_req_t size");

#define UG_PLAY_MOD_REQ_LEN 3
typedef struct {
#define UG_PLAY_MOD_REQ_HANDLE_OFF 0
    uint16_t handle;
#define UG_PLAY_MOD_REQ_FLAGS_OFF 2
    uint8_t flags;
} ug_play_mod_req_t;
UG_STATIC_ASSERT(sizeof(ug_play_mod_req_t) == 3, "ug_play_mod_req_t size");

#define UG_CONTROL_REQ_LEN 3
typedef struct {
#define UG_CONTROL_REQ_PLAY_ID_OFF 0
    uint16_t play_id;
#define UG_CONTROL_REQ_ACTION_OFF 2
    uint8_t action;
} ug_control_req_t;
UG_STATIC_ASSERT(sizeof(ug_control_req_t) == 3, "ug_control_req_t size");

#define UG_SEEK_MOD_REQ_LEN 5
typedef struct {
#define UG_SEEK_MOD_REQ_PLAY_ID_OFF 0
    uint16_t play_id;
#define UG_SEEK_MOD_REQ_ORDER_OFF 2
    uint16_t order;
#define UG_SEEK_MOD_REQ_ROW_OFF 4
    uint8_t row;
} ug_seek_mod_req_t;
UG_STATIC_ASSERT(sizeof(ug_seek_mod_req_t) == 5, "ug_seek_mod_req_t size");

#define UG_SET_MIX_REQ_LEN 4
typedef struct {
#define UG_SET_MIX_REQ_MUSIC_MASTER_OFF 0
    uint8_t music_master;
#define UG_SET_MIX_REQ_FX_MASTER_OFF 1
    uint8_t fx_master;
#define UG_SET_MIX_REQ_MUSIC_GAIN_OFF 2
    uint8_t music_gain;
#define UG_SET_MIX_REQ_FX_GAIN_OFF 3
    uint8_t fx_gain;
} ug_set_mix_req_t;
UG_STATIC_ASSERT(sizeof(ug_set_mix_req_t) == 4, "ug_set_mix_req_t size");

#define UG_SET_TEMPO_REQ_LEN 2
typedef struct {
#define UG_SET_TEMPO_REQ_SPEED_OFF 0
    uint8_t speed;
#define UG_SET_TEMPO_REQ_BPM_OFF 1
    uint8_t bpm;
} ug_set_tempo_req_t;
UG_STATIC_ASSERT(sizeof(ug_set_tempo_req_t) == 2, "ug_set_tempo_req_t size");

#define UG_PLAY_FX_REQ_LEN 8
typedef struct {
#define UG_PLAY_FX_REQ_HANDLE_OFF 0
    uint16_t handle;
#define UG_PLAY_FX_REQ_PREFERRED_VOICE_OFF 2
    uint16_t preferred_voice;
#define UG_PLAY_FX_REQ_PRIORITY_OFF 4
    uint8_t priority;
#define UG_PLAY_FX_REQ_GAIN_OFF 5
    uint8_t gain;
#define UG_PLAY_FX_REQ_PAN_OFF 6
    uint8_t pan;
#define UG_PLAY_FX_REQ_FLAGS_OFF 7
    uint8_t flags;
} ug_play_fx_req_t;
UG_STATIC_ASSERT(sizeof(ug_play_fx_req_t) == 8, "ug_play_fx_req_t size");

#define UG_PLAY_FX_RESP_LEN 4
typedef struct {
#define UG_PLAY_FX_RESP_INSTANCE_ID_OFF 0
    uint16_t instance_id;
#define UG_PLAY_FX_RESP_VOICE_COUNT_OFF 2
    uint16_t voice_count;
} ug_play_fx_resp_t;
UG_STATIC_ASSERT(sizeof(ug_play_fx_resp_t) == 4, "ug_play_fx_resp_t size");

#define UG_QUEUE_ADD_REQ_LEN 6
typedef struct {
#define UG_QUEUE_ADD_REQ_HANDLE_OFF 0
    uint16_t handle;
#define UG_QUEUE_ADD_REQ_REPEATS_OFF 2
    uint16_t repeats;
#define UG_QUEUE_ADD_REQ_GAIN_OFF 4
    uint8_t gain;
#define UG_QUEUE_ADD_REQ_PAN_OFF 5
    uint8_t pan;
} ug_queue_add_req_t;
UG_STATIC_ASSERT(sizeof(ug_queue_add_req_t) == 6, "ug_queue_add_req_t size");

#define UG_QUEUE_INFO_REQ_LEN 1
typedef struct {
#define UG_QUEUE_INFO_REQ_INDEX_OFF 0
    uint8_t index;
} ug_queue_info_req_t;
UG_STATIC_ASSERT(sizeof(ug_queue_info_req_t) == 1, "ug_queue_info_req_t size");

#define UG_QUEUE_INFO_RESP_LEN 8
typedef struct {
#define UG_QUEUE_INFO_RESP_COUNT_OFF 0
    uint8_t count;
#define UG_QUEUE_INFO_RESP_ACTIVE_INDEX_OFF 1
    uint8_t active_index;
#define UG_QUEUE_INFO_RESP_HANDLE_OFF 2
    uint16_t handle;
#define UG_QUEUE_INFO_RESP_REPEATS_OFF 4
    uint16_t repeats;
#define UG_QUEUE_INFO_RESP_GAIN_OFF 6
    uint8_t gain;
#define UG_QUEUE_INFO_RESP_PAN_OFF 7
    uint8_t pan;
} ug_queue_info_resp_t;
UG_STATIC_ASSERT(sizeof(ug_queue_info_resp_t) == 8, "ug_queue_info_resp_t size");

#define UG_FX_STATUS_REQ_LEN 0x10
typedef struct {
#define UG_FX_STATUS_REQ_SESSION_OFF 0
    uint64_t session;
#define UG_FX_STATUS_REQ_SNAPSHOT_SEQ_OFF 8
    uint32_t snapshot_seq;
#define UG_FX_STATUS_REQ_FIRST_OFF 0xC
    uint16_t first;
#define UG_FX_STATUS_REQ_MAX_RECORDS_OFF 0xE
    uint16_t max_records;
} ug_fx_status_req_t;
UG_STATIC_ASSERT(sizeof(ug_fx_status_req_t) == 16, "ug_fx_status_req_t size");

#define UG_FXREC_LEN 0x10
typedef struct {
#define UG_FXREC_INSTANCE_ID_OFF 0
    uint16_t instance_id;
#define UG_FXREC_VOICE_COUNT_OFF 2
    uint16_t voice_count;
#define UG_FXREC_HANDLE_OFF 4
    uint16_t handle;
#define UG_FXREC_STATE_OFF 6
    uint8_t state;
#define UG_FXREC_CHANNELS_OFF 7
    uint8_t channels;
#define UG_FXREC_SOURCE_FRAME_OFF 8
    uint32_t source_frame;
#define UG_FXREC_GAIN_OFF 0xC
    uint8_t gain;
#define UG_FXREC_PAN_OFF 0xD
    uint8_t pan;
#define UG_FXREC_PRIORITY_OFF 0xE
    uint8_t priority;
#define UG_FXREC_FLAGS_OFF 0xF
    uint8_t flags;
} ug_fxrec_t;
UG_STATIC_ASSERT(sizeof(ug_fxrec_t) == 16, "ug_fxrec_t size");

#define UG_SNAPSHOT_LEN 0x40
typedef struct {
#define UG_SNAPSHOT_SNAPSHOT_SEQ_OFF 0
    uint32_t snapshot_seq;
#define UG_SNAPSHOT_SESSION_OFF 4
    uint64_t session;
#define UG_SNAPSHOT_OUTPUT_FRAMES_OFF 0xC
    uint64_t output_frames;
#define UG_SNAPSHOT_PLAY_ID_OFF 0x14
    uint16_t play_id;
#define UG_SNAPSHOT_RESERVED20_OFF 0x16
    uint16_t reserved20;
#define UG_SNAPSHOT_STATE_OFF 0x18
    uint8_t state;
#define UG_SNAPSHOT_KIND_OFF 0x19
    uint8_t kind;
#define UG_SNAPSHOT_CHANNELS_OFF 0x1A
    uint16_t channels;
#define UG_SNAPSHOT_OBJECT_OFF 0x1C
    uint16_t object;
#define UG_SNAPSHOT_RESERVED30_OFF 0x1E
    uint16_t reserved30;
#define UG_SNAPSHOT_SOURCE_FRAME_OFF 0x20
    uint32_t source_frame;
#define UG_SNAPSHOT_ORDER_OFF 0x24
    uint16_t order;
#define UG_SNAPSHOT_ROW_OFF 0x26
    uint8_t row;
#define UG_SNAPSHOT_TICK_OFF 0x27
    uint8_t tick;
#define UG_SNAPSHOT_SPEED_OFF 0x28
    uint8_t speed;
#define UG_SNAPSHOT_BPM_OFF 0x29
    uint8_t bpm;
#define UG_SNAPSHOT_PEAK_LEFT_OFF 0x2A
    uint16_t peak_left;
#define UG_SNAPSHOT_PEAK_RIGHT_OFF 0x2C
    uint16_t peak_right;
#define UG_SNAPSHOT_AUDIO_UNDERRUNS_OFF 0x2E
    uint32_t audio_underruns;
#define UG_SNAPSHOT_LAST_AUDIO_ERROR_OFF 0x32
    uint8_t last_audio_error;
#define UG_SNAPSHOT_RESERVED51_OFF 0x33
    uint8_t reserved51;
#define UG_SNAPSHOT_VOICE_COUNT_OFF 0x34
    uint16_t voice_count;
#define UG_SNAPSHOT_FX_COUNT_OFF 0x36
    uint16_t fx_count;
#define UG_SNAPSHOT_TRANSFER_ID_OFF 0x38
    uint32_t transfer_id;
#define UG_SNAPSHOT_TRANSFER_DONE_OFF 0x3C
    uint16_t transfer_done;
#define UG_SNAPSHOT_TRANSFER_LENGTH_OFF 0x3E
    uint16_t transfer_length;
} ug_snapshot_t;
UG_STATIC_ASSERT(sizeof(ug_snapshot_t) == 64, "ug_snapshot_t size");

#define UG_GS_DESC_LEN 9
typedef struct {
#define UG_GS_DESC_COMMAND_OFF 0
    uint8_t command;
#define UG_GS_DESC_HAS_PRE_OFF 1
    uint8_t has_pre;
#define UG_GS_DESC_PRE_OFF 2
    uint8_t pre;
#define UG_GS_DESC_POST_COUNT_OFF 3
    uint8_t post_count;
#define UG_GS_DESC_POST_PTR_OFF 4
    uint16_t post_ptr;
#define UG_GS_DESC_REPLY_COUNT_OFF 6
    uint8_t reply_count;
#define UG_GS_DESC_REPLY_PTR_OFF 7
    uint16_t reply_ptr;
} ug_gs_desc_t;
UG_STATIC_ASSERT(sizeof(ug_gs_desc_t) == 9, "ug_gs_desc_t size");

#define UG_CATALOG_REC_LEN 0x10
typedef struct {
#define UG_CATALOG_REC_MODE_OFF 0
    uint8_t mode;
#define UG_CATALOG_REC_FLAGS_OFF 1
    uint8_t flags;
#define UG_CATALOG_REC_RESERVED_OFF 2
    uint16_t reserved;
#define UG_CATALOG_REC_OFFSET_OFF 4
    uint32_t offset;
#define UG_CATALOG_REC_LENGTH_OFF 8
    uint32_t length;
#define UG_CATALOG_REC_CRC32_OFF 0xC
    uint32_t crc32;
} ug_catalog_rec_t;
UG_STATIC_ASSERT(sizeof(ug_catalog_rec_t) == 16, "ug_catalog_rec_t size");

#define UG_FW_CATALOG_LEN 0x94
typedef struct {
#define UG_FW_CATALOG_MAGIC_OFF 0
    uint8_t magic[4];
#define UG_FW_CATALOG_MAJOR_OFF 4
    uint8_t major;
#define UG_FW_CATALOG_MINOR_OFF 5
    uint8_t minor;
#define UG_FW_CATALOG_COUNT_OFF 6
    uint8_t count;
#define UG_FW_CATALOG_RECORD_SIZE_OFF 7
    uint8_t record_size;
#define UG_FW_CATALOG_TOTAL_BYTES_OFF 8
    uint32_t total_bytes;
#define UG_FW_CATALOG_RESERVED_OFF 0xC
    uint32_t reserved;
#define UG_FW_CATALOG_RECORDS_OFF 0x10
    ug_catalog_rec_t records[8];
#define UG_FW_CATALOG_CATALOG_CRC32_OFF 0x90
    uint32_t catalog_crc32;
} ug_fw_catalog_t;
UG_STATIC_ASSERT(sizeof(ug_fw_catalog_t) == 148, "ug_fw_catalog_t size");

#define UG_MEDIA_INFO_LEN 0x12
typedef struct {
#define UG_MEDIA_INFO_VERSION_OFF 0
    uint8_t version;
#define UG_MEDIA_INFO_UNITS_OFF 1
    uint8_t units;
#define UG_MEDIA_INFO_FORMATS_OFF 2
    uint8_t formats;
#define UG_MEDIA_INFO_PORTS_OFF 3
    uint8_t ports;
#define UG_MEDIA_INFO_CHANGE_OFF 4
    uint16_t change;
#define UG_MEDIA_INFO_KINDS_OFF 6
    uint8_t kinds[6];
#define UG_MEDIA_INFO_STATES_OFF 0xC
    uint8_t states[6];
} ug_media_info_t;
UG_STATIC_ASSERT(sizeof(ug_media_info_t) == 18, "ug_media_info_t size");

#define UG_MEDIA_VOLUME_LEN 0x28
typedef struct {
#define UG_MEDIA_VOLUME_UNIT_OFF 0
    uint8_t unit;
#define UG_MEDIA_VOLUME_KIND_OFF 1
    uint8_t kind;
#define UG_MEDIA_VOLUME_STATE_OFF 2
    uint8_t state;
#define UG_MEDIA_VOLUME_FILESYSTEM_OFF 3
    uint8_t filesystem;
#define UG_MEDIA_VOLUME_CHANGE_OFF 4
    uint16_t change;
#define UG_MEDIA_VOLUME_SECTORS_OFF 6
    uint32_t sectors;
#define UG_MEDIA_VOLUME_SERIAL_OFF 0xA
    uint32_t serial;
#define UG_MEDIA_VOLUME_LABEL_OFF 0xE
    uint8_t label[24];
#define UG_MEDIA_VOLUME_REASON_OFF 0x26
    uint8_t reason;
#define UG_MEDIA_VOLUME_RESERVED_OFF 0x27
    uint8_t reserved;
} ug_media_volume_t;
UG_STATIC_ASSERT(sizeof(ug_media_volume_t) == 40, "ug_media_volume_t size");

#define UG_MEDIA_DIR_REQ_LEN 3
typedef struct {
#define UG_MEDIA_DIR_REQ_UNIT_OFF 0
    uint8_t unit;
#define UG_MEDIA_DIR_REQ_FIRST_OFF 1
    uint16_t first;
} ug_media_dir_req_t;
UG_STATIC_ASSERT(sizeof(ug_media_dir_req_t) == 3, "ug_media_dir_req_t size");

#define UG_MEDIA_DIR_HEADER_LEN 4
typedef struct {
#define UG_MEDIA_DIR_HEADER_NEXT_OFF 0
    uint16_t next;
#define UG_MEDIA_DIR_HEADER_COUNT_OFF 2
    uint8_t count;
#define UG_MEDIA_DIR_HEADER_END_OFF 3
    uint8_t end;
} ug_media_dir_header_t;
UG_STATIC_ASSERT(sizeof(ug_media_dir_header_t) == 4, "ug_media_dir_header_t size");

#define UG_MEDIA_ENTRY_LEN 0xB
typedef struct {
#define UG_MEDIA_ENTRY_SIZE_OFF 0
    uint32_t size;
#define UG_MEDIA_ENTRY_DATE_OFF 4
    uint16_t date;
#define UG_MEDIA_ENTRY_TIME_OFF 6
    uint16_t time;
#define UG_MEDIA_ENTRY_ATTR_OFF 8
    uint8_t attr;
#define UG_MEDIA_ENTRY_NAME_LENGTH_OFF 9
    uint8_t name_length;
#define UG_MEDIA_ENTRY_ALT_LENGTH_OFF 0xA
    uint8_t alt_length;
} ug_media_entry_t;
UG_STATIC_ASSERT(sizeof(ug_media_entry_t) == 11, "ug_media_entry_t size");

#define UG_MEDIA_OPEN_REQ_LEN 2
typedef struct {
#define UG_MEDIA_OPEN_REQ_UNIT_OFF 0
    uint8_t unit;
#define UG_MEDIA_OPEN_REQ_FLAGS_OFF 1
    uint8_t flags;
} ug_media_open_req_t;
UG_STATIC_ASSERT(sizeof(ug_media_open_req_t) == 2, "ug_media_open_req_t size");

#define UG_MEDIA_TRACK_LEN 0x18
typedef struct {
#define UG_MEDIA_TRACK_FORMAT_OFF 0
    uint8_t format;
#define UG_MEDIA_TRACK_CHANNELS_OFF 1
    uint8_t channels;
#define UG_MEDIA_TRACK_BITS_OFF 2
    uint8_t bits;
#define UG_MEDIA_TRACK_FLAGS_OFF 3
    uint8_t flags;
#define UG_MEDIA_TRACK_RATE_OFF 4
    uint32_t rate;
#define UG_MEDIA_TRACK_DURATION_MS_OFF 8
    uint32_t duration_ms;
#define UG_MEDIA_TRACK_BITRATE_OFF 0xC
    uint32_t bitrate;
#define UG_MEDIA_TRACK_FILE_SIZE_OFF 0x10
    uint32_t file_size;
#define UG_MEDIA_TRACK_RESERVED_OFF 0x14
    uint32_t reserved;
} ug_media_track_t;
UG_STATIC_ASSERT(sizeof(ug_media_track_t) == 24, "ug_media_track_t size");

#define UG_MEDIA_STATE_LEN 0x30
typedef struct {
#define UG_MEDIA_STATE_STATE_OFF 0
    uint8_t state;
#define UG_MEDIA_STATE_REASON_OFF 1
    uint8_t reason;
#define UG_MEDIA_STATE_FORMAT_OFF 2
    uint8_t format;
#define UG_MEDIA_STATE_CHANNELS_OFF 3
    uint8_t channels;
#define UG_MEDIA_STATE_BITS_OFF 4
    uint8_t bits;
#define UG_MEDIA_STATE_UNIT_OFF 5
    uint8_t unit;
#define UG_MEDIA_STATE_PLAY_ID_OFF 6
    uint16_t play_id;
#define UG_MEDIA_STATE_RATE_OFF 8
    uint32_t rate;
#define UG_MEDIA_STATE_POSITION_MS_OFF 0xC
    uint32_t position_ms;
#define UG_MEDIA_STATE_DURATION_MS_OFF 0x10
    uint32_t duration_ms;
#define UG_MEDIA_STATE_BITRATE_OFF 0x14
    uint32_t bitrate;
#define UG_MEDIA_STATE_FILL_OFF 0x18
    uint32_t fill;
#define UG_MEDIA_STATE_BUFFER_OFF 0x1C
    uint32_t buffer;
#define UG_MEDIA_STATE_UNDERRUNS_OFF 0x20
    uint32_t underruns;
#define UG_MEDIA_STATE_BAD_FRAMES_OFF 0x24
    uint32_t bad_frames;
#define UG_MEDIA_STATE_CHANGE_OFF 0x28
    uint16_t change;
#define UG_MEDIA_STATE_FLAGS_OFF 0x2A
    uint8_t flags;
#define UG_MEDIA_STATE_REQUEST_OFF 0x2B
    uint8_t request;
#define UG_MEDIA_STATE_LOADED_OFF 0x2C
    uint32_t loaded;
} ug_media_state_t;
UG_STATIC_ASSERT(sizeof(ug_media_state_t) == 48, "ug_media_state_t size");

#define UG_MEDIA_LOAD_REQ_LEN 2
typedef struct {
#define UG_MEDIA_LOAD_REQ_UNIT_OFF 0
    uint8_t unit;
#define UG_MEDIA_LOAD_REQ_KIND_OFF 1
    uint8_t kind;
} ug_media_load_req_t;
UG_STATIC_ASSERT(sizeof(ug_media_load_req_t) == 2, "ug_media_load_req_t size");

#define UG_MEDIA_LOAD_RESP_LEN 6
typedef struct {
#define UG_MEDIA_LOAD_RESP_HANDLE_OFF 0
    uint16_t handle;
#define UG_MEDIA_LOAD_RESP_SIZE_OFF 2
    uint32_t size;
} ug_media_load_resp_t;
UG_STATIC_ASSERT(sizeof(ug_media_load_resp_t) == 6, "ug_media_load_resp_t size");

#define UG_MEDIA_STATS_LEN 0x30
typedef struct {
#define UG_MEDIA_STATS_DECODE_US_OFF 0
    uint32_t decode_us;
#define UG_MEDIA_STATS_DECODE_MAX_US_OFF 4
    uint32_t decode_max_us;
#define UG_MEDIA_STATS_DECODE_FRAMES_OFF 8
    uint32_t decode_frames;
#define UG_MEDIA_STATS_READ_BYTES_OFF 0xC
    uint32_t read_bytes;
#define UG_MEDIA_STATS_READ_US_OFF 0x10
    uint32_t read_us;
#define UG_MEDIA_STATS_READ_MAX_US_OFF 0x14
    uint32_t read_max_us;
#define UG_MEDIA_STATS_RETRIES_OFF 0x18
    uint32_t retries;
#define UG_MEDIA_STATS_SLICE_MAX_US_OFF 0x1C
    uint32_t slice_max_us;
#define UG_MEDIA_STATS_STACK_FREE_OFF 0x20
    uint32_t stack_free;
#define UG_MEDIA_STATS_SD_LATE_OFF 0x24
    uint32_t sd_late;
#define UG_MEDIA_STATS_USB_EVENTS_OFF 0x28
    uint32_t usb_events;
#define UG_MEDIA_STATS_RESERVED_OFF 0x2C
    uint32_t reserved;
} ug_media_stats_t;
UG_STATIC_ASSERT(sizeof(ug_media_stats_t) == 48, "ug_media_stats_t size");

#define UG_PAGE_REQ_LEN 0x10
typedef struct {
#define UG_PAGE_REQ_SESSION_OFF 0
    uint64_t session;
#define UG_PAGE_REQ_SNAPSHOT_SEQ_OFF 8
    uint32_t snapshot_seq;
#define UG_PAGE_REQ_FIRST_OFF 0xC
    uint16_t first;
#define UG_PAGE_REQ_MAX_RECORDS_OFF 0xE
    uint16_t max_records;
} ug_page_req_t;
UG_STATIC_ASSERT(sizeof(ug_page_req_t) == 16, "ug_page_req_t size");

#define UG_PAGE_HEADER_LEN 0x14
typedef struct {
#define UG_PAGE_HEADER_SESSION_OFF 0
    uint64_t session;
#define UG_PAGE_HEADER_SNAPSHOT_SEQ_OFF 8
    uint32_t snapshot_seq;
#define UG_PAGE_HEADER_FIRST_OFF 0xC
    uint16_t first;
#define UG_PAGE_HEADER_COUNT_OFF 0xE
    uint16_t count;
#define UG_PAGE_HEADER_TOTAL_OFF 0x10
    uint16_t total;
#define UG_PAGE_HEADER_RECORD_SIZE_OFF 0x12
    uint16_t record_size;
} ug_page_header_t;
UG_STATIC_ASSERT(sizeof(ug_page_header_t) == 20, "ug_page_header_t size");

#define UG_VOICEREC_LEN 0x14
typedef struct {
#define UG_VOICEREC_VOICE_ID_OFF 0
    uint16_t voice_id;
#define UG_VOICEREC_INSTANCE_ID_OFF 2
    uint16_t instance_id;
#define UG_VOICEREC_HANDLE_OFF 4
    uint16_t handle;
#define UG_VOICEREC_LOGICAL_CHANNEL_OFF 6
    uint16_t logical_channel;
#define UG_VOICEREC_SOURCE_FRAME_OFF 8
    uint32_t source_frame;
#define UG_VOICEREC_PEAK_OFF 0xC
    uint16_t peak;
#define UG_VOICEREC_PERIOD_OFF 0xE
    uint16_t period;
#define UG_VOICEREC_NOTE_OFF 0x10
    uint8_t note;
#define UG_VOICEREC_VOLUME_OFF 0x11
    uint8_t volume;
#define UG_VOICEREC_PAN_OFF 0x12
    uint8_t pan;
#define UG_VOICEREC_FLAGS_OFF 0x13
    uint8_t flags;
} ug_voicerec_t;
UG_STATIC_ASSERT(sizeof(ug_voicerec_t) == 20, "ug_voicerec_t size");

#pragma pack(pop)

#endif /* UG_WIRE_H */
