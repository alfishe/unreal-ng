# Proposal

Adopt the design as the WD1793 / 1818VG93 of the emulator, in the feature
[2026-12-28-wd1793-die-model](../../../docs/inprogress/2026-12-28-wd1793-die-model/README.md).

## Settled

**Permission.** The emulator is GPLv3 and has to ship the 256 words of the ROM, and the interpreter is written after the
authors' RTL. Their repository is public without a license file; the authors agreed to the use (told to the project's
owner, 2026-12-29). The landing that adds the ROM names them and the source beside it.

**WD1772** (+D, DISCiPLE; decided by the owner 2026-12-29). Its microprogram is not dumped. The current class stays for it and
only for it, and is **renamed to `WD1772`** (`wd1772.{h,cpp}`), without the WD1793's branches. Two controllers in the project are
accepted. Today it is created in one place, `plusdcard.cpp`, with `WdVariant::Wd1772`.

The rename comes last (step 6): until the WD1793 has left the class, the name would be wrong for most of its users.

## Steps

1. **Done.** The new core beside the old one behind the feature `fdcmicrocode`, off by default, with the emulator's interface
   around it: ports, notifications, debugger, history, TTD
   ([the engine](../../../docs/emulator/design/io/fdc/wd1793-microcode-engine.md)). The bench runs against the RTL from
   `tools/verification/fdc/`, its recorded runs are `core-tests`. FM tracks read and format too (step 4, the first half).
2. **Done.** Fast disk: the chip runs ahead to the next DRQ or INTRQ when the program looks, and takes a written register before
   the next write, as the WAIT of the FPGA boards does: no lost sector number at 7 / 14 MHz.
3. **Done.** Tests: the WD1793 port tests and TR-DOS FORMAT run on both engines, with the time a program spends between two
   accesses. What still differs with the engine on is reference data (saved snapshots, device lists, TTD sizes, an old
   recording), for step 5. The scenario sets with the RTL's answers stay outside the repository.
4. **Done.** The drive side at other data rates: HD (Sprinter), the ZX Evolution's 2 MHz between a step and the first byte,
   tracks of another rate or density. The lockstep bench has a profile for each of the first two. Not modeled, as in the
   state machine: the Sprinter's 2 MHz while it positions the head in DD.
5. The disk collection, old against new: **done**, 3723 images, every group of differences explained
   ([results](../../../docs/emulator/design/io/fdc/wd1793-microcode-engine.md#compared-with-the-state-machine)). Then the
   switch, not made yet: the new core is the default, the reference data is recorded again. On a machine with a faster CPU the
   chip loses register writes as the die does
   ([ZX Evolution at 7 MHz](../../../docs/emulator/design/io/fdc/wd1793-microcode-engine.md#a-turbo-cpu-the-zx-evolution)).
6. The WD1793's code leaves the old class, `WdVariant` and `Is1772()` go, the class and its files become `WD1772`.

## Open

**Old time travel recordings of a WD1793.** Step 1 replays them on the old core, step 6 removes it. Before step 6: either such
recordings are refused with a clear message, or the old WD1793 code stays for them, and then the class is not a WD1772 only.

## If it is not adopted

Keep the current code. The scenario sets stay useful for it: 107 of 3374 still differ from the RTL, most of them reset
during a command.
