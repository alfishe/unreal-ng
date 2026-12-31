# Third-party notices

unreal-ng is licensed under the GNU General Public License v3.0 or later (see [LICENSE](LICENSE)).
It bundles or links the following third-party components. Each keeps its own license file where one is
vendored; the table records the license as evidenced in this repository and how the component is used.
INI parsing is own code (`core/src/common/inifile.{h,cpp}`); the former vendored simpleini header and its
GPL-incompatible convertutf.{c,h} companion were removed on 2026-09-17 (audit item B3).
Full audit: `docs/inprogress/2026-09-02-gplv3-licensing/license-audit.md`.

## Heritage

Parts of the emulator core (Z80 core and opcode tables, memory paging, WD1793/FDD, HDD/ATA, port decoding,
sound rendering, `z80asm`) are a re-engineered port of **UnrealSpeccy 0.3x** by SMT, Alone Coder and deathsoft.
Portions Copyright (C) SMT, Alone Coder, deathsoft. The license of the original sources is being confirmed
(see the audit, item P1); the affected files carry inline attribution comments.

The CHD hard-disk format code (`core/src/emulator/io/storage/chd/`: container, Huffman and FLAC coding) is own code
written from MAME's `chd.cpp`, `chdcodec.cpp`, `huffman.cpp` and `flac.cpp` (BSD-3-Clause, Aaron Giles and the MAME
contributors) as the format reference; no MAME source is vendored.

## Components compiled into shipped binaries

| Component | Location | License | Use |
|-----------|----------|---------|-----|
| zstd 1.5.7 | `core/src/3rdparty/zstd/` | BSD-3-Clause (dual BSD/GPL-2.0; BSD elected) | static |
| LZMA SDK 19.00 (also the CHD `lzma` codec) | `core/src/3rdparty/liblzma/` | Public domain | static |
| miniaudio 0.11.21 | `core/src/3rdparty/miniaudio/` | Public domain / MIT-0 | header |
| blip_buf (C++ port of Shay Green's blip_buf 1.1.0) | `core/src/3rdparty/blip_buf/` | LGPL-2.1-or-later | static |
| ymfm @ 81aec25c (with local TTD patch and the CSM key-on fix ported from Furnace, see `PATCHES.md` there) | `core/src/3rdparty/ymfm/` | BSD-3-Clause | static |
| unreal-z80 0.5.0 @ a0433ec (General Sound coprocessor core; see `README.md` there) | `core/src/3rdparty/unreal-z80/` | MIT | static |
| z84c15, a fork of unreal-z80 0.5.0 @ a0433ec (the Sprinter's Zilog Z84C15 CPU; local changes in `README.md` there) | `core/src/3rdparty/z84c15/` | MIT | static |
| unreal-next-z80, the ZX Spectrum Next's Z80N CPU: a fork of the z84c15 core (unreal-z80 0.5.0 @ a0433ec) without the chip; local changes in `README.md` there | `core/src/3rdparty/unreal-next-z80/` | MIT | static |
| Ultra GS firmware core (PicoGUS mode 8, witchcraft2001/picogus @ 7bc87e96, with a media player added; see `VENDORED.md` there); in it libmad 0.15.1b's MP3 transform (GPL-2.0-or-later), emu8950 (MIT), FatFs (ChaN, BSD-style) | `core/src/3rdparty/ultrags/` | GPL-2.0-or-later | static |
| lodepng 20200306 | `core/src/3rdparty/lodepng/` | zlib | static |
| miniz 3.1.2 (zlib streams of SZX snapshots, the CHD `zlib` codec; see `CMakeLists.txt` there) | `core/src/3rdparty/miniz/` | MIT | static |
| digestpp | `core/src/3rdparty/digestpp/` | Public domain | header |
| minimp3 (lieff) | `core/src/3rdparty/minimp3/` | CC0-1.0 | header (NeoGS MP3 decoder) |
| tinywav | `core/src/3rdparty/tinywav/` | ISC | static |
| simple-fft | `core/src/3rdparty/simple-fft/` | MIT | header |
| CLI11 2.5.0 | `core/src/3rdparty/cli11/`, `core/automation/cli/lib/cli11/` | BSD-3-Clause | header |
| message-center | `core/src/3rdparty/message-center/` | project code (GPL-3.0-or-later) | static |
| gif.h (Charlie Tangora) | `core/recording/src/3rdparty/gif/` | Public domain | static |
| NVIDIA nvEncodeAPI.h | `core/recording/src/platform/windows/nvEncodeAPI.h` | MIT | header; the driver DLL is loaded at run time and never shipped |
| Drogon 1.9.11 | `core/automation/webapi/lib/drogon/` | MIT | static |
| Trantor | `core/automation/webapi/lib/drogon/trantor/` | BSD-3-Clause | static |
| wepoll | `.../trantor/third_party/wepoll/` | BSD-2-Clause | static (Windows) |
| mman-win32 | `.../drogon/third_party/mman-win32/` | MIT | static (Windows) |
| jsoncpp 1.9.5 | `core/automation/webapi/lib/jsoncpp/` | Public domain / MIT | static |
| zlib 1.3.1 | `core/automation/webapi/lib/zlib/` | zlib | static |
| Mbed TLS 4.1.2 with TF-PSA-Crypto (host TLS of the emulated network modules; see `README.md` there) | `core/src/3rdparty/mbedtls/` | Apache-2.0 (dual Apache-2.0/GPL-2.0-or-later; Apache elected) | static |
| Lua 5.4.7 | `core/automation/lua/lib/lua/` | MIT | static |
| sol2 3.5.0 | `core/automation/lua/lib/sol2/` | MIT | header |
| pybind11 2.13.6 | `core/automation/python/3rdparty/pybind11/` | BSD-3-Clause | header |
| CPython 3.13.1 | fetched at configure time (`core/automation/python/CMakeLists.txt`) | PSF-2.0 | static |
| Qt 6 (Gui, Widgets, Multimedia, Network) | system / aqtinstall | LGPL-3.0 | dynamic |
| QHexView 5.0 | `unreal-qt/3rdparty/QHexView-5.0/` | MIT | static |
| ayumi (interpolation filter excerpt) | `core/src/common/sound/filters/filter_interpolate.h` | MIT | source |
| rasm 3.3.x crunchers in unreal-asm: LZ4 1.7 (BSD-2-Clause), Exomizer 2 (Magnus Lind's license: free use with attribution, its text says non-commercial, non-profit), salvador 1.4.2, apultra 1.3.6, lzsa 1.3.5 (zlib), libdivsufsort (MIT), ports of rasm's LZ48/LZ49 (MIT) and ZX7 (BSD-3-Clause); each LICENSE next to its sources | `core/src/3rdparty/unreal-asm/src/compress/` | see each `LICENSE` | static |

## Stream Deck companion (`UNREAL_STREAMDECK`, off by default)

| Component | Location | License | Use |
|-----------|----------|---------|-----|
| hidapi 0.15.0 (mac, windows, linux hidraw backends) | `companions/streamdeck/3rdparty/hidapi/` | BSD-3-Clause (triple BSD / GPL-3.0 / original; BSD elected) | static |
| nlohmann/json 3.11.3 | `companions/streamdeck/3rdparty/nlohmann/` | MIT | header |
| cpp-httplib 0.61.0 | `companions/streamdeck/3rdparty/httplib.h` | MIT | header (automation server) |
| fkYAML 0.5.0 | `companions/streamdeck/3rdparty/fkYAML.hpp` | MIT | header (scenario YAML) |
| rapidcsv 9.07 | `companions/streamdeck/3rdparty/rapidcsv.h` | BSD-3-Clause | header (scenario CSV / TSV) |
| nanosvg | `companions/streamdeck/3rdparty/nanosvg.h`, `nanosvgrast.h` | zlib | header (SVG icons) |
| stb_image | `companions/streamdeck/3rdparty/stb_image.h` | MIT / public domain | header (image loading) |
| TooJpeg (commit 341de5c295e4), altered: the base of the JPEG encoder | `companions/streamdeck/lib/src/jpeg.cpp` (notice in the file) | zlib | static (JPEG encoder; arithmetic after libjpeg / libjpeg-turbo, IJG / BSD-3-Clause) |

## Debuggers (`debuggers/`: `UNREAL_DEBUGGER_QT`, `UNREAL_TUI_DEBUGGERS`)

| Component | Location | License | Use |
|-----------|----------|---------|-----|
| eCat3 debugger window (Mikhail Revzin, <https://github.com/Ptr314/ecat3>, `dev` @ 27a98108; adapted, see `tools/poc/041-ecat-debugger/`) | `debuggers/qt/ecat/` | GPL-3.0-or-later | static (unreal-debugger) |
| FTXUI 7.1.0 | `debuggers/tui/lib/ftxui/` | MIT | static (terminal debuggers) |
| Z80Ex 1.1.21 (the mock machine and its disassembler) | `debuggers/tui/lib/z80ex/` | GPL-2.0 ("Released under GNU GPL v2"; "or later" not stated) | static (terminal debuggers) |
| SDL 3.4.18 (the pixel window; video and the 2D renderer only) | `lib/SDL/` (submodule; else an installed SDL3) | zlib | static (terminal debuggers, in every package) |

## Tools, tests and benchmarks only

| Component | Location | License |
|-----------|----------|---------|
| googletest 1.15.2 | `lib/googletest/` (submodule) | BSD-3-Clause |
| Google Benchmark 1.9.0 | `lib/benchmark/` (submodule) | Apache-2.0 |
| rapidyaml 0.9.0 / c4core | `core/src/3rdparty/rapidyaml/` | MIT |
| nlohmann/json 3.12.0 | `core/src/3rdparty/json/` | MIT (unused) |
| vcd-writer | `core/src/3rdparty/vcd-writer/` | MIT (unused) |
| libwave | `core/src/3rdparty/wave/` | MIT (unused) |
| ownShell | `testclient/src/3rdparty/ownshell/` | MIT |
| FastLZ 0.5.0 | `tools/poc/010-ttd-compression/cpp/vendored/fastlz/` | MIT |
| python-cmake-buildsystem, cmake-python-build | `core/automation/python/3rdparty/` | Apache-2.0 (unused) |
| NeoGS flash parts (loader, main ROM v1.11, FPGA boot + configuration) from the NedoPC `ngs` sources | `tools/neogs/parts/`, packed into `data/rom/neogs/full_ngs.rom` | treated as MIT (no licence file upstream) |
| Z80 test suites: ZEXALL (GPL-2.0-or-later), z80test by Patrik Rak (MIT), z80bltst (MIT), Z80 XCF Flavor (GPL-3.0-or-later), FUSE test vectors (GPL-2.0-or-later) | `data/testsoft/`, `core/tests/z80/`, `testdata/z80/` | as listed |
| Timing Test v0.3 by Patrik Rak (contention / I/O timing, GPL) | `testdata/contention/rak-timing-test/` | GPL |
| libspectrum 1.5.0 (Fuse's library; linked by the SZX reference tool only, not by unreal-ng; installed from the system) | `tools/verification/szx/szxtool.c` | GPL-2.0-or-later |

## Not covered by the GPL

* ROM images under `data/rom/` and `data/testrom/` — firmware of the respective machines, see
  [data/rom/README-ROMS.md](data/rom/README-ROMS.md).
* Third-party programs used as test fixtures under `testdata/` — see [testdata/NOTICE.md](testdata/NOTICE.md).
* Datasheets and books under `docs/` (Western Digital FD179X datasheet, "The Complete Spectrum ROM Disassembly")
  remain the property of their publishers and are included for reference only.

## Items still being resolved (not compatible or unverified)

* `data/fonts/consolas.ttf` and `debuggers/qt/resources/fonts/Consolas.ttf` (the debugger window's font, from eCat3) —
  Microsoft Consolas is proprietary and must be replaced by an OFL font before publication.
* `debuggers/tui/lib/z80ex/` — Z80Ex states GPL v2 without "or later"; GPL-2.0-only code is not compatible with the
  GPL-3.0 terminal debuggers it links into (unverified: upstream may intend "or later").
