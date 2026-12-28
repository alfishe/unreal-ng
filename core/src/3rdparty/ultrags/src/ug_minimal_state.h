/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Per-card state of ug_minimal.c: its file-scope variables, unchanged. */
#pragma once
#include "ug_current.h"

enum { IDLE,RX,EXEC,REPLY,FAULT,CANCEL };
struct ug_minimal_state {
    unsigned frame_state;
    uint8_t request[134],response[134], used,total,read_index;
    uint8_t error,gs_error,gs_in,gs_out,gs_command,gs_flags;
    bool transport_fault;
    uint8_t snap_index;
    uint32_t command_started;
    bool had_transfer;
    uint8_t reset_gs;
    uint32_t last_byte;
    uint8_t boot_state;
    uint64_t session_id;
};

#define frame_state (ug_current->minimal->frame_state)
#define request (ug_current->minimal->request)
#define response (ug_current->minimal->response)
#define used (ug_current->minimal->used)
#define total (ug_current->minimal->total)
#define read_index (ug_current->minimal->read_index)
#define error (ug_current->minimal->error)
#define gs_error (ug_current->minimal->gs_error)
#define gs_in (ug_current->minimal->gs_in)
#define gs_out (ug_current->minimal->gs_out)
#define gs_command (ug_current->minimal->gs_command)
#define gs_flags (ug_current->minimal->gs_flags)
#define transport_fault (ug_current->minimal->transport_fault)
#define snap_index (ug_current->minimal->snap_index)
#define command_started (ug_current->minimal->command_started)
#define had_transfer (ug_current->minimal->had_transfer)
#define reset_gs (ug_current->minimal->reset_gs)
#define last_byte (ug_current->minimal->last_byte)
#define boot_state (ug_current->minimal->boot_state)
#define session_id (ug_current->minimal->session_id)
