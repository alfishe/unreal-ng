# Analysis

## Accuracy

The current code describes behaviours one by one, so it is right where a scenario led somebody to look. The interpreter
has no such list. Reset during a command, a command written while BUSY, the late unloading of the head: they came out
right without a line written for them.

The errors found on the way were in four places, none of them a behaviour of a command: the phase of the clock window at
power-on, the bus access treated as a moment, a mark found in the last cell of read mode, and the bench's drive.

## Speed

The expectation was that one word per data bit would be the risk. It is not, for two reasons:

- A busy current controller runs its state machine after **every Z80 instruction**. The interpreter runs only when
  somebody looks. That is why the whole emulator gets faster on macOS although the chip does more.
- An idle chip repeats one word, and the repetitions are skipped.

On the old Xeon a word costs 2.4 times as much and the balance turns to +6..7 % on a disk that never rests. Ordinary
programs are not slower there either.

The first version failed A4: a machine whose software never touches port #FF holds the chip in reset, and that wait was
not skipped (+73 % host time). It shows where the risk is: any endless wait that the skipping does not know costs 1 %
(macOS) to 2.5 % (Linux) of a real-time second. One such wait remains, a search with HLT low: the index input is held
low, so the search never ends, as on the chip.

## What the numbers do not say

- **Fast disk was off.** By default the emulator compresses the controller's timing and traps ROM loops. The
  interpreter has nothing for that yet; its counterpart is running the chip ahead to the next DRQ.
- "Equal to the RTL" is equal to a model of the die, not to a measured chip.
- Not tried in the emulator: the TR-DOS FORMAT command, the disks that need READY = HLD, other machines than Pentagon.
- The code lines counted are the chip. Notifications, the debugger's view, history, sounds of the drive and the
  automation planes hang on the current class and have to be kept; their size was not measured.

## Second round

3372 of 3374 scenarios looked like the end of it, and were not: a bench that looks at the chip through a board, a drive and a host
that behaves sees few of the ways two events can meet. Compared at the pins, on random pins, the same code differed from the
RTL within milliseconds. The errors were where the first round had a rule instead of a mechanism (how read mode begins and
ends), in what happens between the ends of words, and in the shortcuts (skipped waits).

Two of them came from the question whether a chip that is computed late is still right. It was, for programs; the shortcut
around it was not: a skipped wait could jump over an index edge, and the CRC register did not move meanwhile.

The mutants were worth their time twice: survivors pointed at pins the bench never moved, and `t - 1` against `t - 2` at the
beginning of an access was a real error, found by the bench only hours of emulated time later.

What random runs find gets rarer, not zero: 12 differences in 4800 runs, then 3 in 6000, 2 in 12 000, 2 in 12 000, and none in
12 000 with the final code. "Equal" rests on that, it is not a proof.
