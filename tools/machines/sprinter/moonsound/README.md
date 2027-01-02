# moonplay: a VGM player for a MoonSound in the Sprinter's ISA slot

`MOONPLAY.EXE` plays VGM files for the YMF278B (OPL4) on a MoonSound in ISA slot 1 or 2, on a card with the chip or on a
PicoGUS with the MoonSound firmware (alfishe/picogus, branch `feat/moonsound`). The ports and the two boards:
[sprinter-slots.md](../../../../docs/features/sprinter-slots.md#moonsound).

```bash
python3 moonbuild.py -o MOONPLAY.EXE --sjasmplus /path/to/sjasmplus     # sjasmplus 1.20+
```

On the Sprinter: `MOONPLAY TUNE.VGM`. Any key stops. A tune with a loop plays until a key.

- **The wave ROM of a PicoGUS.** The card has none when the power comes on. Put the 2 MB image beside the program or into the
  current folder as `YRW801.ROM`; `data/rom/opl4/` has it. The program loads it once, later starts find it on the card. The
  first 16 KB go last, so a ROM whose loading was broken off is loaded again.
- **Files.** Up to 2 MB, unpacked (a `.VGZ` is gzip). Commands for the YMF278B (`#D0`), YMF262 (`#5E`, `#5F`) and YM3812
  (`#5A`) play, sample blocks for the chip's RAM (type `#87`) are loaded, everything else is skipped.
- **Time** comes from the chip's timer 1: 32 steps are exactly 114 samples of 44100 Hz. A tune's own writes to the
  timer registers are left out.

## A VGM from a Spectrum program

The emulator writes down what a program sends to the chip, `history2vgm.py` makes a VGM of it:

```bash
# a Pentagon with a MoonSound plays; `history` names the device whose records are "OPL4 register writes"
curl -X POST $B/$ID/history/zxbus.2/config -H 'Content-Type: application/json' -d '{"mode":"ring","stream":"/path/writes.jsonl"}'
python3 history2vgm.py writes.jsonl -o TUNE.VGM
```

Checked in the emulator on 2027-01-02, on no real card: the first 31 s of a tune of `moonsound_5.trd`, over 8400
writes, arrive in the same order with the same values as on the Pentagon, on both boards; the ROM of a PicoGUS loads in
about 10 s.
