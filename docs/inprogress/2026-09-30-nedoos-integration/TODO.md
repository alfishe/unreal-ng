# TODO: NedoOS integration

Index: [README.md](README.md).

## Done

- 2026-09-30: network adapter catalog, W5300 model reference, wizcfg analysis,
  network TDD.

- 2026-09-30: requirements for the NedoOS layer (NK-1..NK-20).
- 2026-09-30: live trace of `zxdb.com` on the full card: it polls port `#03AB`
  (Wiznet W5300 family, not emulated) and hangs on "Sending request...".
- 2026-09-30: requirements checked live with a Python prototype over the
  WebAPI (tasks, page owners, pipes, sockets, open files, call trace, a direct
  kernel call, ending the stuck call); findings in the kernel reference, new
  NK-21..NK-23. The prototype is POC
  [020-nedoos-layer](../../../tools/poc/020-nedoos-layer/).
- 2026-10-05 (`3914f691d`): the runtime change of the ZX-bus network cards
  (`network set card=`, `POST /network/config {card}`, `network_configure`, the Network window's card
  boxes) is a slot change applied by a restart (ZX-bus slots owner decision Q11,
  [tdd.md §16](../2026-10-03-zx-bus-slots/tdd.md#16-q11-as-built-the-network-card-change-is-a-slot-change-2026-10-05));
  [tdd-network.md](tdd-network.md) notes it.

## Remaining

- ~~"SD card lost" with the whole release~~ not a size problem; it follows a live card swap + first reset, which is the ERS working as designed ([overview](nedoos-overview-and-release.md)). ATM3 floppy and hard-disk boot also explained there. Left: ATM710 hard disk (ATM IDE, `osatm2hd.$C`) not attempted.

- Network adapters ([tdd-network.md](tdd-network.md) §15): N0, N1a, N1b (ZXNETUSB / W5300 +
  virtual network) and the card INT on master; N2 COM port on master
  ([reference-evo-com-port.md](reference-evo-com-port.md)); N3 ESP modules (ESPNET 1.27 and AT)
  on master 8237edc2 ([reference-esp-modules.md](reference-esp-modules.md)), zxdb live over
  both. Also on master: settings per slot from the machine's capabilities
  (`PortDecoder::DescribeNetwork`; `Card=` a list with `ZXWIFI`, `ZxWifi=`, `ComFlavor=` gone),
  the ZX-Evo AVR UART always present, every AVR firmware release as `[EVO] Avr=`, the /WAIT
  model ISR + loop phase + service ([reference-evo-com-port.md](reference-evo-com-port.md) §3, §9).
  Moon Rabbit Fusion (`mrfue`) over `ComPort=AT` fetches a gopher `.mod` into the GS
  (`GSNedoOsMoonRabbit_Test.V6MoonRabbitStreamsAModFromTheNetwork`), once the ESP's power-up lines are
  taken before it starts (they wait for RTS, then flood the FIFO during Moon Rabbit's `ATE0`: see
  the gs-debugger TODO item 11).
  Open: Karabas net-tools check, the ZX-Evo AVR FIFO question
  (reference-esp-modules.md Part 4); the AVR version string (Gluk cells #F0..#FF) still
  says "ZXEvo 4M" 07.01.2026 whatever `Avr=` picks (the old releases' tags and CRCs are not
  in the sources); the ZiFi API under a TS firmware on BaseConf (N5). The Qt Network window
  (Tools > Network, Ctrl+5: settings built from the machine's capabilities, live state tree)
  is on master 157bc4fae; settings changed there or by automation are not written back to the INI. N4 (ATM2 COM
  through the keyboard controller, the ATM2IOESP card) done 2026-10-02; N5 ZiFi: the TS AVR side with
  `ZiFi=AT` done 2026-10-02 ([2026-10-02-tsconf-zifi](../2026-10-02-tsconf-zifi/TODO.md)), the native
  protocol (`ZIFI-NATIVE`, the file bridge) and the ESP-AT 2.2.x dialect done 2026-10-04 (`384d52356`), the
  ZiFi DMA device (Z2) open, SMB and the online update are PLAN #92; N6 AY-UART open (no code, nobody on it); debugging per
  [tdd-network-debugging.md](tdd-network-debugging.md) later.
- Answer the open questions in the requirements (§5), then a design for the layer.
- Emulator prerequisites (NK-23): both ATM register sets in the paging state,
  SD / IDE sector reads. Page-qualified breakpoints on every surface done (`896a0d7ba`, 2026-10-03).
- [x] Bug, separate fix: `GET /memory/ram/{page}/{offset}` with a negative offset
  returned host process memory: strict page / offset validation (`d7fb2a4a9`, 2026-10-01).
- Implementation: layer core, surfaces, tests; adapters in priority order. Partly on master
  (`2e20bac69` 2026-10-23, `b475b64a8` 2026-10-24): the `NedoOsAnalyzer`
  (id `nedoos`) in `core/src/debugger/analyzers/nedoos/` — kernel detection by the pgsys entry
  stubs, page-pinned traps on `CALL #0005` / the `#0004` QUIT stub, the decoded BDOS stream
  (76 command names, YIELD/PRCHAR-class calls counted not streamed), the app-table and
  `tsys_pages` owner polling, and the QUIT audit finding "task exits owning pages"
  (a synthetic `leak.com` covers it in `core/tests/debugger/analyzers/nedoos/`). One
  `IOSAnalyzer` branch in the WebAPI/CLI/Python/Lua surfaces serves every OS analyzer
  (`analyzer nedoos events|state` in the CLI). Driving both OS analyzers from MCP/WebAPI/CLI/Lua/Python,
  with the leak-and-hungriness runbooks: [../2026-10-04-estex-dss-debugging/osaware-recipes.md](../2026-10-04-estex-dss-debugging/osaware-recipes.md).
  Task names, stdio wiring, time quanta, pipes and FAT files in the snapshot (`b475b64a8`). Not built yet: per-task
  memory view and writes (NK-6, NK-8), the console layers (NK-9), direct kernel calls and task control (NK-11,
  NK-12, NK-22), sockets (NK-14), debugger integration (NK-16), the kernel-busy report (NK-21); nobody on them.
- Side note: AVR hard reset from the PS/2 stream (Ctrl-Alt-Del, F12,
  PrintScreen) and the hard vs. soft reset split (hard reset clears the PS/2
  log) are not emulated.
- Postponed (hardware on the desk): test a real ESP on USB through `SERIAL:` (ESPNET
  and AT firmware, auto-reset adapters), sources in
  [reference-evo-com-port.md](reference-evo-com-port.md) §8; alongside the Greaseweazle /
  KryoFlux bridge ([PLAN.md](../PLAN.md) #12).
