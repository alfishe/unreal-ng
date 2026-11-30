# TPTASK.ELF

`../TPTASK.ELF` is built from `tptask.c`: a VDAC4 ESP app that logs THREADPTR (`rur.threadptr`) in `main` and `start`
(the Arduino loop task), in `poll` (the `zifi-net` task) and in one task of its own. Test:
`Vdac4EspAppHost_Test.EveryTaskHasItsOwnThreadPointer` (`core/tests/emulator/machines/tsconf/vdac4espapphost_test.cpp`).

Built with the ESP-IDF 6.0 Xtensa toolchain (esp-15.2.0_20251204) and `zm_app.h` of the VDAC4 SDK
(https://github.com/andrewinsidelazarev/VDAC4, `ESP32 S3 Zero N8R8/Firmware/modules/sdk/include`):

```bash
xtensa-esp32s3-elf-gcc -std=gnu11 -Os -fPIC -mlongcalls -fvisibility=hidden -I<sdk include> -c tptask.c -o tptask.o
xtensa-esp32s3-elf-gcc -nostdlib -nostartfiles -shared -fPIC -Wl,-e,main -Wl,-Bsymbolic tptask.o -o TPTASK.ELF
xtensa-esp32s3-elf-strip --strip-unneeded --remove-section=.comment --remove-section=.got.loc \
    --remove-section=.dynamic --remove-section=.xt.lit --remove-section=.xt.prop --remove-section=.xtensa.info TPTASK.ELF
```

Check that `.text`'s size is a multiple of 4 (`readelf -S`). The firmware's loader (`esp_elf.c`, and the emulator's
`EspElfLoad` after it) rounds `.text` up to 4 and maps an address to the first section that holds it, so with an odd
`.text` that `.rodata` follows at once, the first bytes of `.rodata` resolve into `.text` (its I-bus alias): the
first string reads as garbage, on the board as in the emulator. `-ffunction-sections -fdata-sections
-Wl,--gc-sections` gave a `.text` of 0xEB bytes here.
