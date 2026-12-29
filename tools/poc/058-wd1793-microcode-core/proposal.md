# Proposal

Adopt the design as the WD1793 / 1818VG93 of the emulator, in the feature
[2026-12-28-wd1793-die-model](../../../docs/inprogress/2026-12-28-wd1793-die-model/README.md).

## Settled

**Permission.** The emulator is GPLv3 and has to ship the 256 words of the ROM, and the interpreter is written after the
authors' RTL. Their repository is public without a license file; the authors agreed to the use (told to the project's
owner, 2026-12-29). The landing that adds the ROM names them and the source beside it.

## To decide first

**WD1772** (+D, DISCiPLE). Its microprogram is not dumped. Recommended: it keeps the current class, reduced to what
the WD1772 needs, and the WD1793 leaves that class.

## Steps

1. The new core beside the old one behind a switch, with the emulator's interface around it: notifications, debugger,
   TTD (the 112 bytes; old recordings keep the old core), drive sounds.
2. Fast disk: run the chip ahead to the next DRQ or INTRQ when fast loading is armed.
3. Tests: the scenario sets with the RTL's answers as test data (a small part in the normal run, all of it in the long
   tier); the present WD1793 tests where they test behaviour and not the old state machine.
4. FM and 2 MHz compared with the RTL (the bench has to be rebuilt without its MFM-only option).
5. The disk collection: old against new, then the switch, then the old WD1793 code goes.

## If it is not adopted

Keep the current code. The scenario sets stay useful for it: 107 of 3374 still differ from the RTL, most of them reset
during a command.
