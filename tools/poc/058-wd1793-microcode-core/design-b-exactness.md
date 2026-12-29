# Design, second round: exact at the pins

The first round compared answers to a host through a board and a drive. This one compares the chip itself with the RTL, pin
for pin and register for register on every cycle of 28 MHz (`cosim/`). What that changed in `cpp/vg93.h`:

## Lazy, and still exact

The chip is not computed once a frame. It is brought up to the cycle of every port access, so a program that polls `#FF`
during a transfer (a byte lasts 112 T) makes it advance at every poll. The end of the frame is only for a program that does
not look. Each word ends at its own time whenever it is computed: a byte nobody fetched is overwritten by the next one and
sets Lost Data in the same word as on the die.

This is checked in two ways: the 3374 scenarios give the same bytes when the chip is advanced every 4 T-states; and the
lockstep bench runs a second, lazy copy beside the one it advances every cycle, and compares them.

**It holds only while everything that touches the chip says when.** Before a pin changes (another disk, READY, /MR, port
`#FF`) the chip has to have run up to that moment, then `PinsChanged()`. A board that wires DRQ or INTRQ to NMI, INT or WAIT,
a debugger that shows the registers, and drive sounds need `Run()` at the time they look. An integration has to make these
calls; the experiment in the emulator does it for port accesses only.

## Time

| State | What counts | Cost |
|---|---|---|
| `steady` | whole words of the divider | one step per word, waits are skipped |
| read mode | edges of RCLK, from the data separator | one step per cell |
| neither | every rising edge of CLK and edge of RCLK | a few words around read mode, /MR and a change of CLK |

The third state replaced two hand-made rules of the first round (how read mode begins and drains).

## What the die does between the ends of words

- **Second half.** DRQ, READ_PEND and INTRQ are RS latches that act in the last CLK period of a word. An access that begins or
  ends there, or one cycle beside its border, gives another result. `Settle()` evaluates them when the bus, a pin or the half
  changes, and at the end of a word; words without an access cost nothing extra.
- **Flux before read mode.** The die samples the disk all the time, with the divider's cells. Steady words do not. `Replay()`
  does it afterwards: it starts far enough back that all four states of the two input latches lead to the same one.
- **CRC in idle words.** The register shifts in every word, and WRITE TRACK can put it on the disk (F7 without F5). A skipped
  wait multiplies it by x^n.

## Pins added

`/WF`, `/TEST`, `/VFOE`, RG, TG43, EARLY and LATE, a CLK that changes its rate at any time, RCLK of any rate with jitter, and an
RCLK that stops. An emulator needs few of them; they are there because the comparison should have no blind spot.
