/* CACHE.ELF: a VDAC4 ESP app that uses the app cache on the USB drive (cache_*, ABI 1.23, firmware 0.1.193) and
 * link_burst_dma (ABI 1.22) and logs every answer, for the emulated firmware's tests. All of it runs in a task of its
 * own; the last line is "CACHE: done". Build: see README.md next to this file. */
#include "zm_app.h"
#include <stddef.h>
#include <stdint.h>

static const zm_core_t* core;
static uint8_t data[6000];
static uint8_t back[6100];
static uint32_t words[300];

static uint32_t sum(const uint8_t* p, uint32_t n)
{
    uint32_t s = 0;
    for (uint32_t i = 0; i < n; i++)
        s = s * 31 + p[i];
    return s;
}

static void each(void* context, const char* name, uint32_t size, uint32_t stamp)
{
    (void)stamp;
    core->log("CACHE: %s list %s %u", (const char*)context, name, (unsigned)size);
}

static void worker(void* arg)
{
    (void)arg;
    if (core->size < offsetof(zm_core_t, cache_list) + sizeof(core->cache_list))
    {
        core->log("CACHE: table %u too short", (unsigned)core->size);
        core->log("CACHE: done");
        for (;;)
            core->delay(1000);
    }
    for (uint32_t i = 0; i < sizeof(data); i++)
        data[i] = (uint8_t)(i * 7 + (i >> 8));
    core->log("CACHE: ready %d", core->cache_ready());

    void* file = 0;
    uint32_t size = 99;
    int r = core->cache_open("SUB/T.BIN", ZM_CACHE_WRITE, &file, &size);
    core->log("CACHE: open write %d size %u", r, (unsigned)size);
    int w1 = core->cache_write(file, data, 1000);
    int w2 = core->cache_write(file, data + 1000, 4999);
    int w3 = core->cache_write(file, data + 5999, 1);
    core->log("CACHE: writes %d %d %d", w1, w2, w3);
    core->log("CACHE: list sub %d", core->cache_list("SUB", each, "during"));
    core->log("CACHE: close keep %d", core->cache_close(file, 1));

    uint32_t got = 0;
    r = core->cache_open("SUB/T.BIN", ZM_CACHE_READ, &file, &size);
    uint32_t before = core->millis();
    int rd = core->cache_read(file, 0, back, sizeof(back), &got);
    uint32_t took = core->millis() - before;
    core->log("CACHE: open read %d size %u read %d got %u same %d", r, (unsigned)size, rd, (unsigned)got,
              got == sizeof(data) && sum(back, got) == sum(data, sizeof(data)));
    core->log("CACHE: read took %s", took >= 3 ? "drive time" : "no time");
    core->log("CACHE: remove open %d", core->cache_remove("SUB/T.BIN"));
    core->log("CACHE: close read %d", core->cache_close(file, 0));
    core->log("CACHE: list sub %d", core->cache_list("SUB", each, "after"));
    core->log("CACHE: list none %d", core->cache_list("NONE", each, "none"));
    int removed = core->cache_remove("SUB/T.BIN");
    core->log("CACHE: remove %d again %d", removed, core->cache_remove("SUB/T.BIN"));
    core->log("CACHE: bad name %d", core->cache_open("../X", ZM_CACHE_WRITE, &file, &size));
    core->log("CACHE: missing %d", core->cache_open("NONE.BIN", ZM_CACHE_READ, &file, &size));

    void* handles[5] = {0};
    int opened[5];
    for (int i = 0; i < 5; i++)
    {
        char name[8] = {'H', (char)('0' + i), 0};
        opened[i] = core->cache_open(name, ZM_CACHE_WRITE, &handles[i], &size);
    }
    core->log("CACHE: handles %d %d %d %d %d", opened[0], opened[1], opened[2], opened[3], opened[4]);
    for (int i = 0; i < 4; i++)
        core->cache_close(handles[i], 0);

    for (uint32_t i = 0; i < 300; i++)
        words[i] = 0xA0000000u | i;
    int b = core->link_burst_dma(0x40000, words, 300, ZM_LINK_NOWAIT);
    core->log("CACHE: burst %d wait %d", b, core->link_burst_wait());
    core->log("CACHE: done");
    for (;;)
        core->delay(1000);
}

static int start(const zm_core_t* c)
{
    (void)c;
    return core->task_start(worker, 0, 8192, 3, -1) == ZM_OK ? ZM_OK : ZM_ERROR;
}

static void stop(void) {}

static int command(uint8_t cmd, const uint8_t* payload, uint16_t length)
{
    (void)cmd;
    (void)payload;
    (void)length;
    return ZM_ERROR;
}

int main(int argc, char** argv)
{
    static const zm_app_t app = {.size = sizeof(zm_app_t), .abi_major = 1, .abi_minor = 0, .name = "cache",
                                 .version = "0.1", .command_first = 0x7E, .command_last = 0x7E, .start = start,
                                 .stop = stop, .command = command};
    if (argc != 3)
        return 0;
    core = (const zm_core_t*)argv[1];
    *(const zm_app_t**)argv[2] = &app;
    return 1;
}
