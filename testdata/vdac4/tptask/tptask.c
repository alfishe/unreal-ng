/* TPTASK.ELF: a VDAC4 ESP app that logs THREADPTR in every context the firmware runs it in (main and start on the
 * Arduino loopTask, poll on zifi-net, one task of its own). HMM2's pthread emulation keys threads by THREADPTR and
 * refuses to start when it is 0 (HMM2-VDAC4 main/hmm_app.c); this app checks the same contract on the emulated host.
 * Build: see README.md next to this file. */
#include "zm_app.h"
#include <stdint.h>

static const zm_core_t* core;
static uint32_t mainId, startId;
static volatile uint32_t taskId, pollId;

static uint32_t thread_id(void)
{
    uint32_t id;
    __asm__ volatile("rur.threadptr %0" : "=a"(id));
    return id;
}

static void worker(void* arg)
{
    (void)arg;
    taskId = thread_id();
    core->log("TPTASK: task %08x", (unsigned)taskId);
    for (;;)
        core->delay(1000);
}

static int start(const zm_core_t* c)
{
    (void)c;
    startId = thread_id();
    core->log("TPTASK: main %08x start %08x", (unsigned)mainId, (unsigned)startId);
    return core->task_start(worker, 0, 4096, 3, -1) == ZM_OK ? ZM_OK : ZM_ERROR;
}

static void stop(void) {}

static int command(uint8_t cmd, const uint8_t* data, uint16_t length)
{
    (void)cmd;
    (void)data;
    (void)length;
    return ZM_ERROR;
}

static void poll(uint32_t now)
{
    (void)now;
    if (pollId == 0)
    {
        pollId = thread_id();
        core->log("TPTASK: poll %08x", (unsigned)pollId);
    }
}

int main(int argc, char** argv)
{
    static const zm_app_t app = {sizeof(zm_app_t), 1, 0, "tptask", "0.1", 0x7E, 0x7E, start, stop, command, poll};
    if (argc != 3)
        return 0;
    core = (const zm_core_t*)argv[1];
    mainId = thread_id();
    *(const zm_app_t**)argv[2] = &app;
    return 1;
}
