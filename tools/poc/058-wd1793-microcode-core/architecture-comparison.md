# Two architectures of one chip: the current WD1793 and the microcode core

What differs between `core/src/emulator/io/fdc/wd1793.{h,cpp}` (**current**, at `fbd0455e9`) and
[`cpp/vg93.h`](cpp/vg93.h) (**microcode**, this POC): modules, state, time, and the flow of every kind of command.
Numbers in the form `161` are addresses in the chip's ROM. How the interpreter works inside is in
[design-a-microcode.md](design-a-microcode.md), the measurements are in
[measurements](measurements-2026-12-29-accuracy-and-speed.md).

1. [In one table](#1-in-one-table)
2. [Modules](#2-modules)
3. [State](#3-state)
4. [Time: who runs the chip and when](#4-time-who-runs-the-chip-and-when)
5. [The engine: a state machine and a processor](#5-the-engine-a-state-machine-and-a-processor)
6. [Flows](#6-flows)
7. [The disk side](#7-the-disk-side)
8. [Where the lines are](#8-where-the-lines-are)
9. [What the current class does and the POC does not](#9-what-the-current-class-does-and-the-poc-does-not)
10. [After an adoption](#10-after-an-adoption)

## 1. In one table

| | Current | Microcode |
|---|---|---|
| What is modelled | the behaviour of commands, seen from the outside | the die: registers, counters, serial unit, detectors, sequencer |
| Where a command is described | C++: 11 `cmd*` functions, 29 states, a queue of closures | the ROM: 256 words of 19 bits. No command has code of its own |
| Unit of work | an event: "the next byte", "the ID is found", "the step is over" | a microword: 4 us in MFM, one data bit while reading |
| Unit of time | T-state of 3.5 MHz | 1/28 us (8 per T-state) |
| What drives it | every Z80 instruction while awake, every port access, the frame end | port accesses and the frame end only |
| Finding a sector | looked up in the sector index, then the time until it passes under the head is computed | the bits under the head go through the mark detector and the comparator |
| CRC | computed over the stored sector when it is over | a bit per word, in the chip's register |
| Status register | a stored byte, corrected by command type on each read | formed from the flip-flops on each read |
| Rare cases (a command while BUSY, reset, a late interrupt) | a function each, with a list of states | nothing: they follow from the words |
| State | about 90 fields, 3 raw buffer pointers, a `std::queue` of `std::function` | one flat structure of 184 bytes, and the drive's own few fields |
| Chips | WD1793 and WD1772 in one class (`Is1772()` in 51 places) | FD1793 / 1818VG93 only |

## 2. Modules

### Current

One class is the chip, the board's port `#FF`, the drive's motor, the source of notifications, the port device and the
snapshot format.

```mermaid
flowchart TB
    Z80["Z80 port access"] --> PD["PortDecoder"]
    ML["MainLoop"] -->|"handleStep, after every instruction"| WD
    ML -->|"handleFrameEnd"| WD
    PD -->|"portDeviceIn / Out"| WD

    subgraph WD["class WD1793"]
        direction TB
        Ports["ports 1F 3F 5F 7F FF<br/>ReadRegister, WriteRegister, processBeta128"]
        Proc["process: clock, index, motor,<br/>interrupt conditions, state handler"]
        Cmd["11 cmd functions<br/>startType1 / 2 / 3Command"]
        Fsm["29 states, handler table"]
        Fifo["operation FIFO<br/>closures rebuilt from tags"]
        Special["OverwriteCommand, DispatchSearch,<br/>ForceInterruptWaits, Enter / LeaveMasterReset,<br/>SerialIncrement, BuildReadTrackStream"]
        Status["getStatusRegister<br/>by command type"]
        Snap["TTD state, transfer context"]
        Ports --> Proc
        Ports --> Cmd
        Ports --> Status
        Proc --> Fsm
        Cmd --> Fsm
        Cmd --> Fifo
        Fsm <--> Fifo
        Ports --> Special
        Special --> Fsm
    end

    Fsm -->|"sectors found by index"| Img["DiskImage: Track, Sector"]
    Fsm -->|"setTrack, motor"| Fdd["FDD x 4"]
    Fdd --> Img
    Flaky["FlakySectorEmulator"] --> Fsm
    Fast["DiskFastLoad"] <-->|"drainSectorRead, shorter delays"| WD
    WD -->|"NC_FDC / NC_FDD messages"| UI["Qt widgets, WebSocket"]
    WD -->|"IWD1793Observer"| An["TR-DOS analyzer"]
    Snap --> TTD["time travel"]
```

### Microcode, as the POC has it

Three parts with narrow borders. The chip is a template over its drive and knows no emulator type.

```mermaid
flowchart TB
    Z80["Z80 port access"] --> PD["PortDecoder"] --> Hook["hook in class WD1793<br/>(emulator/experiment.patch)"]
    ML["MainLoop"] -->|"handleFrameEnd"| Hook
    Hook -->|"In, Out, FrameEnd (port, T-states)"| Exp

    subgraph Adapter["emulator/vg93_experiment.h"]
        Exp["Experiment<br/>T-states to 1/28 us, port FF"]
        Drv["ImageDrive<br/>rotation, index, cells, READY = HLD"]
    end

    subgraph Chip["cpp/vg93.h"]
        Rom["Rom: 256 decoded Words"]
        Core["Vg93: Run, EndWord, RclkEdge,<br/>Peek, SkipQuietWords"]
        St["State, 184 bytes"]
        Rom --> Core
        Core <--> St
    end

    File["ROM file named by VG93_ROM"] --> Rom
    Exp -->|"Read / Write (register, begin, end)"| Core
    Exp --> Drv
    Core -->|"Cell, Index, Ready, Track0, WriteProtected,<br/>Step, WriteBegin / Cell / End"| Drv
    Drv --> Img["DiskImage: raw bytes, clock marks, weak bytes"]
    Drv --> Fdd["FDD x 4"]
```

The same `vg93.h` runs over `cpp/drive.h` in the scenario player, without an emulator. That is how it was compared with the
RTL.

### The borders

| Border | Current | Microcode |
|---|---|---|
| Host to chip | `ReadRegister(reg)` / `WriteRegister(reg, value)` at one moment | `Read(reg, begin, end)` / `Write(reg, value, begin, end)`: an access lasts |
| Board to chip | `processBeta128()` sets fields of the chip | the chip asks: `Reset()`, `HeadLoadTiming()`, `Ready(hld)`, `Fm()`; a change is told with `PinsChanged()`, `ClockChanged()` |
| Chip to disk | pointers to `Track` and `Sector`, their bytes, CRC flags and offsets | `Cell(time)`: is there a pulse in this 2 us cell. `WriteCell(bool)` the other way |
| Chip to emulator | messages, observers, haptics, history, logs inside the handlers | none |

## 3. State

```mermaid
classDiagram
    class WD1793_current {
        registers: command, track, sector, data, status, beta128
        FSM: _state, _state2, _delayTStates
        _operationFIFO: queue of FSMEvent
        _currentSector, _currentReadTrack, _writeTrackTarget
        _rawDataBuffer, _idamData, _sectorData
        _bytesToRead, _bytesToWrite, _rotationalDelayTStates
        error flags beside the status byte
        index and motor counters
        overwritten command, pending interrupt, old status window
        reset, step timer offset, rate retry
        read track stream and noise vectors
    }
    class FSMEvent {
        WDSTATE state
        size_t delay
        std_function action
        FifoTag tag
    }
    class State_microcode {
        time: wordEnd, now, divider of CLK
        pc
        registers: cmd, track, sector, data, shift, crc
        latch: busIn, capture, enable
        counters: cnt1, cnt2, bitCount, idBits, stepCount
        read path: window, clockCell, mark flip-flops
        serial unit: carry, compare
        status flip-flops
        write path: clock and data pipelines
    }
    class ImageDrive {
        system register
        rotation origin
        write position and cells
        noise seed
        cache of the byte under the head
    }
    WD1793_current *-- FSMEvent
    State_microcode ..> ImageDrive : asks for cells
```

- **Snapshot.** The current class writes 254 bytes and a transfer context of 112 more; the queue's closures are rebuilt
  from tags and the pointers from offsets (521 code lines). The microcode `State` is copied as bytes. The drive's fields
  (port `#FF`, rotation origin, unfinished written byte, noise seed) are needed too: they are outside `State` and
  the POC has no code to save them.
- **Where the chip is.** Current: a pair of states, a delay, the head of the queue, a decoded command and a few flags, which
  have to agree. Microcode: `pc` and the counters.
- **Status.** Current: `_statusRegister` and the flags `_crc_error`, `_seek_error`, `_record_not_found`, `_lost_data`
  hold the same facts twice. Microcode: one flip-flop per fact.

## 4. Time: who runs the chip and when

### Current: pushed by the CPU

```mermaid
sequenceDiagram
    participant CPU as Z80
    participant ML as MainLoop
    participant WD as WD1793
    loop every instruction while the disk is in use
        CPU->>ML: instruction done
        ML->>WD: handleStep
        WD->>WD: process: clock, index, motor, conditions
        WD->>WD: handler of the state (mostly S_WAIT: delay -= elapsed)
        WD->>WD: compare and publish the visible state
    end
    CPU->>WD: IN 1F
    WD->>WD: process, then the status
    Note over WD: 2 s idle: asleep until the next port access
```

An event happens at the first instruction end after its time. The next delay starts from there, so a transition can move
by part of an instruction. Sleeping, and the shortcut for an idle awake chip, are what keeps an unused disk cheap.

### Microcode: pulled by whoever looks

```mermaid
sequenceDiagram
    participant CPU as Z80
    participant A as Experiment
    participant C as Vg93
    participant D as ImageDrive
    Note over CPU,C: instructions run, the chip does nothing
    CPU->>A: IN 1F at T
    A->>C: Read(0, t, t + 2 T)
    C->>C: BeginAccess: Run(t), hold INTRQ off
    C->>C: Run(end)
    loop every word or cell that has ended by then
        C->>D: Cell / Index / Ready / Track0
        C->>C: EndWord
    end
    C-->>CPU: Peek: the value at the end of the access
    Note over CPU,C: at the end of the frame Run catches up without a port access
```

The words end at their own times however late the chip is asked. Nothing depends on the length of an instruction. This works
because the chip has no line into the Z80 on a Beta 128: INTRQ and DRQ are polled through port `#FF`. A board that wires
them to NMI, INT or WAIT needs `Run` up to the moment of the edge, which the POC does not do. The same holds for whatever
else touches the chip between two port accesses: see [design-b](design-b-exactness.md#lazy-and-still-exact).

### How a wait is paid for

| | Current | Microcode |
|---|---|---|
| Waiting for a step, the settle, an index pulse | one subtraction per instruction plus the rest of `process()` | `SkipQuietWords`: jump to the next index edge, step tick or byte strobe |
| Idle | asleep after 2 s | one word, `003`, repeated and skipped |
| Searching and reading | one event per byte, `process()` per instruction | one word per bit, 250 000 per second, nothing skipped |

## 5. The engine: a state machine and a processor

### Current

The main paths; an error in any state goes to `S_END_COMMAND`, and a delay passes through `S_WAIT`.

```mermaid
stateDiagram-v2
    [*] --> S_IDLE
    S_IDLE --> S_RESTORE_START : RESTORE
    S_IDLE --> S_STEP_START : SEEK
    S_IDLE --> S_STEP_TRACK : STEP
    S_RESTORE_START --> S_STEP_START
    S_STEP_START --> S_STEP_TRACK : TR differs from DR
    S_STEP_START --> S_VERIFY : equal, V = 1
    S_STEP_TRACK --> S_STEP
    S_STEP_TRACK --> S_STEP_TRACK0 : out at track 0
    S_STEP_TRACK0 --> S_VERIFY
    S_STEP --> S_STEP_RATE : pulse
    S_STEP_RATE --> S_STEP_RATE_R0 : r1 = 1
    S_STEP_RATE --> S_STEP_NEXT
    S_STEP_RATE_R0 --> S_STEP_NEXT
    S_STEP_NEXT --> S_STEP_START : SEEK, RESTORE
    S_STEP_NEXT --> S_VERIFY : STEP
    S_VERIFY --> S_END_COMMAND : ID found
    S_VERIFY --> S_SEARCH_FAILED
    S_IDLE --> S_FETCH_FIFO : sector command
    S_IDLE --> S_SEARCH_ID : READ ADDRESS
    S_SEARCH_ID --> S_FETCH_FIFO
    S_SEARCH_ID --> S_SEARCH_FAILED
    S_IDLE --> S_WAIT_INDEX : READ TRACK
    S_WAIT_INDEX --> S_FETCH_FIFO
    S_FETCH_FIFO --> S_READ_SECTOR
    S_FETCH_FIFO --> S_WRITE_SECTOR
    S_FETCH_FIFO --> S_READ_TRACK
    S_FETCH_FIFO --> S_WRITE_TRACK
    S_READ_SECTOR --> S_READ_BYTE
    S_READ_SECTOR --> S_SEARCH_FAILED
    S_READ_TRACK --> S_READ_BYTE
    S_READ_BYTE --> S_READ_BYTE : next byte
    S_READ_BYTE --> S_READ_CRC
    S_READ_CRC --> S_FETCH_FIFO : multiple
    S_READ_CRC --> S_END_COMMAND
    S_WRITE_SECTOR --> S_WRITE_SECTOR_CHECK
    S_WRITE_SECTOR --> S_SEARCH_FAILED
    S_WRITE_SECTOR_CHECK --> S_WRITE_BYTE
    S_WRITE_BYTE --> S_WRITE_BYTE : next byte
    S_WRITE_BYTE --> S_FETCH_FIFO
    S_IDLE --> S_WRITE_TRACK_REQUEST : WRITE TRACK
    S_WRITE_TRACK_REQUEST --> S_WRITE_TRACK_CHECK
    S_WRITE_TRACK_CHECK --> S_WAIT_INDEX
    S_WRITE_TRACK --> S_WRITE_TRACK : next byte
    S_WRITE_TRACK --> S_END_COMMAND
    S_SEARCH_FAILED --> S_END_COMMAND
    S_END_COMMAND --> S_IDLE
```

Not drawn: `S_WRITE_PROTECTED` and `S_SEARCH_NEXT` (a command overwritten during a search). `S_WRITE_CRC` has a handler, but no
transition leads to it.

Each edge carries a delay written in the code: `MicrowordsTStates(67)` for the compare before a step, `4` bytes and `8` words
after the last written byte. Such counts stand in 47 places of `wd1793.cpp`. They were read off the microprogram by hand, so
this machine is a hand-made summary of the ROM.

### Microcode

There is one loop, the same for all commands:

```mermaid
flowchart TB
    Run["Run(t)"] --> Mode{"read mode?"}
    Mode -->|"no"| Due{"word ended by t?"}
    Due -->|"no"| Out["return"]
    Due -->|"yes"| Skip["SkipQuietWords<br/>jump over idle repetitions"]
    Skip --> Div["SteadyWord<br/>encode 2 cells if the write gate is open"]
    Div --> EW
    Mode -->|"yes"| CDue{"cell ended by t?"}
    CDue -->|"no"| Out
    CDue -->|"yes"| Cell["RclkEdge<br/>bit into the 17 bit window,<br/>preamble and mark detectors, clock phase"]
    Cell --> Second{"data cell?"}
    Second -->|"no"| Mode
    Second -->|"yes"| EW

    subgraph EW["EndWord: one microword"]
        direction TB
        N["next address"] --> R["INTRQ, DRQ, Lost Data"]
        R --> S["serial unit: compare or increment"]
        S --> C["CRC and shift register, a bit"]
        C --> F["status flip-flops, counters"]
        F --> H["registers take the host's writes"]
        H --> D["drive lines: HLD, DIRC, STEP"]
        D --> P["pc = next, schedule the next word"]
    end
    EW --> Mode
```

The next address has four sources, in this order:

```mermaid
flowchart LR
    A{"/MR or a waiting<br/>D0h-DFh in a word<br/>with EI?"} -->|"yes"| V["000 reset, 002 interrupt"]
    A -->|"no"| B{"mark found, F7 written,<br/>word's skip condition?"}
    B -->|"yes"| S["pc + 2"]
    B -->|"no"| C{"word's test<br/>or wait holds?"}
    C -->|"yes"| J["jump: high and low<br/>nibble from the word"]
    C -->|"no"| N["pc + 1"]
```

A wait is a word whose jump leads to itself.

### The map of the program

```mermaid
flowchart TB
    W000["000-009 start<br/>BUSY, type I or not, READY"] --> W010["010-022 head load, E delay, TG43"]
    W000 --> W034["034-042 type I decode"]
    W034 --> W053["053-057 TR against DR"]
    W034 --> W043
    W053 -->|"differ"| W043["043-050 TR + 1 or - 1, TR00"]
    W043 --> W058["058-074 step pulse and rate"]
    W058 --> W053
    W058 --> W075["075-077 verify?"]
    W053 -->|"equal"| W075
    W075 -->|"V = 1"| W010
    W010 --> W023["023-028 which command,<br/>write protect"]
    W023 --> W161["161 CNT1: 6 index pulses left?"]
    W161 --> W128["128-150 preamble, A1 A1 A1, FE"]
    W161 -->|"no"| W032["032 Record Not Found"]
    W128 --> W151["151-155 READ ADDRESS"]
    W128 --> W157["157-170, 112-121<br/>track, sector, side, ID CRC"]
    W157 -->|"not this one"| W128
    W157 -->|"read"| W192["090-092, 192-230<br/>gap, data mark, data, CRC"]
    W157 -->|"write"| W172["172-189, 236-253<br/>DRQ, gap, sync, mark, data, CRC, FF"]
    W192 -->|"m = 1"| W161
    W172 -->|"m = 1"| W161
    W023 --> W080["080-087 READ TRACK"]
    W023 --> W096["096-107 WRITE TRACK"]
    W002["002-004 end: BUSY off,<br/>INTRQ, 15 index pulses, HLD off"]
    W075 -->|"V = 0"| W002
    W151 --> W002
    W157 -->|"verify done"| W002
    W192 --> W002
    W172 --> W002
    W080 --> W002
    W096 --> W002
    W032 --> W002
    W002 -->|"new command"| W000
```

**The verify of a SEEK, the search of READ SECTOR and READ ADDRESS are the same words.** In the current class they are
`processVerify`, `locateSectorForType2` and `processSearchID`, three searches kept in step by hand.

## 6. Flows

### SEEK with verify

```mermaid
flowchart LR
    subgraph Cur["Current"]
        direction TB
        a1["cmdSeek<br/>startType1Command"] --> a2["wait 20 words"]
        a2 --> a3{"S_STEP_START<br/>TR == DR?"}
        a3 -->|"no"| a4["wait 67 words"]
        a4 --> a5["S_STEP_TRACK: TR changed,<br/>TR00 test"]
        a5 --> a6["wait for the next 2 ms tick<br/>(offset kept in a field)"]
        a6 --> a7["S_STEP: FDD setTrack, haptics, message"]
        a7 --> a8["S_STEP_RATE, _R0: ticks by r1, r0"]
        a8 --> a3
        a3 -->|"yes"| a9["settle 15 ticks, S_VERIFY"]
        a9 --> a10["look for C == TR among all sectors,<br/>compute when it passes"]
        a10 --> a11["wait, S_END_COMMAND"]
    end
    subgraph Mic["Microcode"]
        direction TB
        b1["cmd latched, 000"] --> b2["034-041"]
        b2 --> b3["053-056: 8 serial compares"]
        b3 -->|"differ"| b4["043-044: serial + 1 or - 1<br/>through the carry"]
        b4 --> b5["045: TR00 test"]
        b5 --> b6["064-066: CNT2 on the step tick, STEP"]
        b6 --> b7["068-073: r1, r0"]
        b7 --> b3
        b3 -->|"equal"| b8["075-076, 010-022: HLD, settle, HLT"]
        b8 --> b9["161, 128-170: read ID fields<br/>until one matches"]
        b9 --> b10["002"]
    end
```

A host that reads the track register during the increment sees a half-shifted value. The current class computes it with
`SerialIncrement(value, up, words)`; in the microcode core it is the register.

### READ SECTOR

```mermaid
sequenceDiagram
    participant H as Host
    participant W as WD1793 (current)
    participant I as DiskImage
    H->>W: OUT 1F, 80h
    W->>W: cmdReadSector, push ReadSector with TR, SR, side
    W->>W: S_FETCH_FIFO: run the closure
    W->>I: locateSectorForType2: next matching ID from the head's position
    I-->>W: Sector (data, CRC flags, offsets)
    W->>W: rotationalDelayToData, wait
    loop sectorSize times
        W->>W: S_READ_BYTE: byte from the buffer, DRQ
        H->>W: IN 7F
    end
    W->>I: S_READ_CRC: isDataCRCValid
    W->>W: m = 1: S_FETCH_FIFO with NextReadSector
    W-->>H: S_END_COMMAND, INTRQ
```

```mermaid
sequenceDiagram
    participant H as Host
    participant C as Vg93 (microcode)
    participant D as Drive
    H->>C: OUT 1F, 80h (into the input latch)
    C->>C: end of a word: cmd = latch, 003 leaves for 000
    C->>C: 000-023: BUSY, READY, HLD, HLT
    loop until an ID matches or CNT1 has seen 6 index pulses
        C->>D: Cell, 16 per byte: 8 clock, 8 data
        C->>C: 128-148: preamble, three A1, FE
        C->>C: 157-170, 112-121: serial compare of C, R, side, then the CRC
    end
    C->>C: 192-216: data mark, record type
    loop CNT1 blocks of 16 bytes
        C->>D: Cell
        C->>C: 221: byte strobe, DR = shift register, DRQ
        H->>C: IN 7F: DRQ off while the access lasts
    end
    C->>C: 225: the CRC register must be 0
    C->>C: 227-230: m = 1, SR + 1, back to 161
    C-->>H: 002: BUSY off, INTRQ
```

| Question | Current | Microcode |
|---|---|---|
| Is the sector there? | known at once, only the time is simulated | known when it has passed |
| No such sector | `S_SEARCH_FAILED` after the time until the 6th index pulse, computed ahead | `161` finds CNT1 at 0 |
| The disk is changed, or the side, during the search | the class has to notice (`onDiskChanged`, `retrySearchAtNewRate`) or keeps its first answer | the next bits are different |
| Lost Data | the byte was not marked as served when the next one is due | the DRQ flip-flop is still set at the byte strobe |
| A damaged CRC | a flag of the stored sector or a CRC over it | the register is not 0 |

### WRITE SECTOR

```mermaid
flowchart LR
    subgraph Cur["Current"]
        direction TB
        a0["write protect, undo copy,<br/>message (BeginSectorWrite)"] --> a1["closure finds the sector"]
        a1 --> a2["wait until the ID has passed"]
        a2 --> a3["S_WRITE_SECTOR: DRQ"]
        a3 --> a4["8 bytes later: S_WRITE_SECTOR_CHECK,<br/>Lost Data ends the command"]
        a4 --> a5["28 bytes later: S_WRITE_BYTE<br/>bytes into Sector data"]
        a5 --> a6["setDataAddressMark,<br/>recalculateDataCRC, dirty"]
    end
    subgraph Mic["Microcode"]
        direction TB
        b1["094: write protect"] --> b2["161-170: ID found"]
        b2 --> b3["171: DRQ"]
        b3 --> b4["172-174: 8 bytes, DR written?<br/>else 029 Lost Data"]
        b4 --> b5["176-189: gap, 12 x 00,<br/>A1 with a missing clock"]
        b5 --> b6["236-244: mark by a0"]
        b6 --> b7["245-249: data"]
        b7 --> b8["250-253: CRC, FF, gate off"]
        b8 --> b9["Drive: 16 cells make a byte<br/>at the position of the head"]
    end
```

The current class changes a sector's data and mark. The microcode core writes everything from the preamble to the FF where
the head is, so a splice lies where a drive would put it. The image keeps whole bytes, so both are rounded to one.

### READ TRACK and WRITE TRACK

| | Current | Microcode |
|---|---|---|
| READ TRACK | `BuildReadTrackStream` runs over the whole track first, models the resynchronization on A1 / C2 and notes the cell of each byte; `S_READ_BYTE` plays that list | `082` with the detector on: a mark restarts the byte counter |
| An unformatted track | a noise buffer made from a seed | the data separator reads a track without pulses |
| WRITE TRACK, first byte | `S_WRITE_TRACK_REQUEST`, `_CHECK`: 3 bytes in constants | `096-100` |
| F5, F6, F7, F8-FE | a `switch` in `processWriteTrack`, `_writeTrackEscapeNext`, `_crcStartPosition` | conditions on `format` in `EndWord`: load A1 or C2, preset or send the CRC |
| After the last byte | `reindex()`: the image finds its sectors again | nothing. An emulator needs the `reindex()`: see [section 9](#9-what-the-current-class-does-and-the-poc-does-not) |

### Force Interrupt

```mermaid
flowchart TB
    subgraph Cur["Current"]
        direction TB
        a1["OUT 1F, Dxh"] --> a2{"ForceInterruptWaits:<br/>is the state in the list?"}
        a2 -->|"yes"| a3["_pendingForceInterrupt,<br/>asked again after every handler"]
        a3 --> a2
        a2 -->|"no"| a4["cmdForceInterrupt: finish a partial write,<br/>empty the queue, clear pointers, BUSY off"]
        a4 --> a5["conditions I0-I2 watched in process<br/>and processFDDIndexStrobe"]
    end
    subgraph Mic["Microcode"]
        direction TB
        b1["cmd = Dxh at the end of a word"] --> b2{"word has EI?"}
        b2 -->|"no"| b3["next word"] --> b2
        b2 -->|"yes"| b4["pc = 002: BUSY off"]
        b4 --> b5["003, 004: InterruptRequest<br/>looks at I0-I3 every word"]
    end
```

### A command written while BUSY

The chip has no protection: the register changes, the running program goes on and tests the new bits.

- **Current:** `OverwriteCommand()` decides from the state, the head of the queue and the remaining delay whether the chip is
  in the settle, in a search or in the data, and rebuilds the queue. `LiveCommand()` gives the bits, `DispatchSearch()`
  restarts the search as another command. 304 of 330 scenarios equal.
- **Microcode:** nothing is written for it; `Test::OpBitClear` reads `cmd`. 330 of 330.

### Reset

- **Current:** `EnterMasterReset()` puts the machine into `S_IDLE` with BUSY, `LeaveMasterReset()` starts a RESTORE and
  corrects the phase of the step timer. 273 of 330 scenarios equal.
- **Microcode:** `pc = 0`, `cmd |= 3`, sector 1, HLD off for as long as the line is low; then the program starts at `000`
  with a RESTORE in the register. 330 of 330.

## 7. The disk side

```mermaid
flowchart LR
    subgraph Cur["Current: from the index"]
        direction TB
        r1["raw bytes"] --> i1["sector index<br/>(ID, data offset, CRC state)"]
        i1 --> q1["which sector?"]
        q1 --> t1["when does it pass?<br/>head angle, byte cell of the track"]
        t1 --> b1["bytes to DR"]
    end
    subgraph Mic["Microcode: from the surface"]
        direction TB
        r2["raw bytes, clock marks, weak bytes"] --> e2["Encode: 16 MFM cells<br/>of the byte under the head"]
        e2 --> c2["Cell: one pulse or none"]
        c2 --> w2["window, detectors, shift register"]
        w2 --> b2["bytes to DR"]
    end
```

| | Current | Microcode |
|---|---|---|
| Rotation | 200 ms always; a longer track has shorter byte cells | a cell is 2 us always; a longer track turns slower |
| Marks | found by the image when it is indexed | `0x4489`, `0x5224` in the window |
| An image without clock marks | the image's own rule | three A1 in a row count as marks |
| Weak bytes | `FlakySectorEmulator` by time and revolution | a noise generator in `Encode` |
| Other density or data rate | tested by `DataRateMatches` and `encoding()` | the POC reads all tracks as MFM at 250 kbit/s |

The first row matters for long protected tracks: the current rule gives the right revolution, the POC's gives the right cell.
A real drive has both, because the long track was written with shorter cells. An adapter for the emulator should take the
current rule and scale the cell.

## 8. Where the lines are

Code lines without blanks and comments. The parts of the current class are counted by function.

| `wd1793.cpp` | Lines | Has a counterpart in the POC |
|---|---|---|
| Chip behaviour: commands, states, status, index, motor | 2349 | yes, `vg93.h` |
| Ports, notifications, observers, sleep, attach | 574 | ports only |
| Snapshots and time travel | 521 | no (the state would be copied) |
| Drive select, clock and data rate policy, WD1772 helpers | 219 | drive select only |
| Text dumps for the log | 207 | no |
| Fast disk | 31 | no |
| Outside functions | 18 | |
| **`wd1793.cpp`** | **3919** | |
| `wd1793.h` | 1234 | |

(The measurements count 3925 for the file; the two counters treat a few comment lines differently.)

| POC | Lines |
|---|---|
| `vg93.h`, the chip | 950 |
| `vg93_experiment.h`, four drives, port `#FF`, the hook | 228 |

**The fair comparison is 2349 lines of behaviour, and a part of the header, against 950.** The first number includes the
WD1772's branches. The other parts of the current class do not go away with a new chip, they move.

## 9. What the current class does and the POC does not

| Function | Users | What a port to the new core needs |
|---|---|---|
| `NC_FDC_*`, `NC_FDD_*` messages | Qt widgets, WebSocket | compare the visible fields after `Run`; steps from `Drive::Step` |
| `IWD1793Observer`, command history | TR-DOS analyzer, automation | a command starts at `000` and ends at `002`: two places in `EndWord` |
| `NoteSlotWrite`, `BeforeTrackWrite`, pending write message | media versions, undo, "unsaved disk" | from `WriteBegin` / `WriteEnd` |
| `reindex()` after a write | image savers, disk explorer | from `WriteEnd`. The POC only marks the track dirty, so the sector index is old after a format |
| TTD state, transfer context | time travel | `State` and the drive's fields; old recordings keep the old core |
| Fast disk: `fastDelay`, `drainSectorRead` | default loading speed | run the chip ahead to the next DRQ |
| Clock 2 MHz, FM, turbo boards, latched clock | Profi, TS-Conf, ATM and others | the chip does all of it, equal to the RTL; the drive side has to give FM and other data rates, the policy is the board's |
| WD1772 | +D, DISCiPLE | its program is not dumped: the current class stays for it |
| Several controllers in one machine | cards with their own controller | the POC's hook is one per process |
| Haptics, sounds | controllers, drive sounds | from `Drive::Step` |

## 10. After an adoption

A proposal, not something that was built ([proposal.md](proposal.md)).

```mermaid
flowchart TB
    PD["PortDecoder, MainLoop,<br/>debugger, TTD, automation"] --> Dev["Floppy controller device<br/>ports, messages, observers, history, snapshot"]
    Dev --> Sel{"chip"}
    Sel -->|"WD1793, 1818VG93"| Core["Vg93: the microcode core"]
    Sel -->|"WD1772"| Old["state machine, reduced to the WD1772"]
    Core --> Drv["drive side over FDD and DiskImage<br/>rotation, cells, writing, reindex"]
    Old --> Img["DiskImage"]
    Drv --> Img
    Board["board: port FF, READY = HLD,<br/>clock and density lines"] --> Core
    Board --> Old
```

What today is one class becomes four parts: the device the emulator sees, the board, the chip, the drive. The chip is
then the only part that has to be compared with the RTL, and it can be tested without an emulator.
