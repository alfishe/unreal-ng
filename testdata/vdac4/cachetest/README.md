# CACHE.ELF

`../CACHE.ELF` is built from `cachetest.c`: a VDAC4 ESP app that calls the app cache on the USB drive (`cache_*`,
ABI 1.23, firmware 0.1.193) and `link_burst_dma` / `link_burst_wait` (ABI 1.22) from a task of its own and logs every
answer (`CACHE: ...`, the last line `CACHE: done`). Tests: `Vdac4EspAppHostCache_Test.*`
(`core/tests/emulator/machines/tsconf/vdac4espapphost_test.cpp`).

Built like [TPTASK.ELF](../tptask/README.md): the ESP-IDF 6.0 Xtensa toolchain (esp-15.2.0_20251204) and `zm_app.h` of
the VDAC4 SDK at 0.1.193 or later (https://github.com/andrewinsidelazarev/VDAC4,
`ESP32 S3 Zero N8R8/Firmware/modules/sdk/include`):

```bash
xtensa-esp32s3-elf-gcc -std=gnu11 -Os -fPIC -mlongcalls -fvisibility=hidden -I<sdk include> -c cachetest.c -o cachetest.o
xtensa-esp32s3-elf-gcc -nostdlib -nostartfiles -shared -fPIC -Wl,-e,main -Wl,-Bsymbolic cachetest.o -o CACHE.ELF
xtensa-esp32s3-elf-strip --strip-unneeded --remove-section=.comment --remove-section=.got.loc \
    --remove-section=.dynamic --remove-section=.xt.lit --remove-section=.xt.prop --remove-section=.xtensa.info CACHE.ELF
```

`.text` is 0x448 bytes (a multiple of 4, see the TPTASK note).
