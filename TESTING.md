# Testing GoodBoy

GoodBoy targets the original monochrome Game Boy (**DMG-CPU 0, A, B and C**)
and the Game Boy Color (**CPU-CGB 0, A, B, C, D and E**), with DMG-B and
CGB-C as the respective defaults. Explicit MGB (Game Boy Pocket), SGB1
and SGB2 hardware selection uses the shared monochrome guest core. DMG-0 uses a separate launch-firmware
handoff derived from boot ROM replay and hardware-specific tests;
all four revisions share the established DMG timing core. DMG-C adds
revision-specific OAM overlap and first-pixel BGP behavior constrained
by AGE hardware results. DMG-A otherwise retains the shared timing path.
The aim is to reproduce hardware behavior, not merely to match another
emulator or obtain a higher test count. Native CGB and
CGB monochrome compatibility mode are distinct execution modes.

A passing test is evidence for the behavior it exercises, not a guarantee of
complete hardware accuracy. Tests written for other hardware revisions may
legitimately produce different results.

## Full-model audit expansion (31 December 2026)

The SGB1/SGB2 MLT_REQ controller counter is now clocked independently of
the packet receiver, including packet reset and data pulses. Both SGB
register tests (`command_mlt_req` and `command_mlt_req_1_incrementing`)
pass on SGB1 and SGB2 in the original v7 and rebuilt SameSuite sets.
All non-SGB model runs retain negative results. The expanded local audit
executes 5,151 distinct ROMs on 13 models (66,963 configurations, 68,671
endpoint rows including historical short-budget/repeated runs). Every
original endpoint row (28,009) and every original independent score
remains exact. The SGB before/after comparison covers 10,570 executions;
10,560 are exact and the ten differences belong only to the two MLT_REQ
tests and their rebuilt variants. Eight terminal cases become passes;
two short-budget fingerprints change without changing their verdict.

The strict model gate separates documented expectations from emulator
reference observations. It reports 63 unexpected passes and 44 failed
positive register cases in the current snapshot including binary rebuild
variants. These are pre-existing conflicts, not newly accepted passes.
CGB-D `channel_1_sweep_restart_2` already incorrectly passed the original
1.1.0 executable and remains a hard XPASS pending hardware correction;
no APU code was changed in this patch. Unknown model oracles are not
hardware passes. The separate release-infrastructure fixture matrix now
contains 664 ROMs × 13 models (8,632 cases) and is likewise deliberately
red until existing strict failures are addressed.


## Current release test matrix

### 1.5.0 release verification — 31 December 2026

The final accepted feature snapshot adds explicit MGB and SGB1 hardware
selection, SGB1/SGB2 startup timing corrections, Game Boy Camera album
export, debugger symbols and instruction tracing, and Mobile Adapter GB
interoperability with asynchronous hostname resolution. BGB and IR
connections now accept hostnames and IPv6 endpoints. The complete 
Windows regression and full local audit passed
following all feature patches. Stretch features were deferred at feature
freeze; this release preparation changes the application version and
documentation only, not production C++ or fixtures.

The independently recorded Linux/GCC headless fixture matrix on the
accepted feature snapshot is:

| Suite | Passed | Known failures | Unexpected | Unexpected passes |
| --- | ---: | ---: | ---: | ---: |
| AGE | 57 | 0 | 0 | 0 |
| GBMicrotest | 960 | 4 | 0 | 0 |
| Mooneye | 651 | 0 | 0 | 0 |
| SameSuite | 320 | 0 | 0 | 0 |
| **Total** | **1,988** | **4** | **0** | **0** |

| Focused comparison | Linux headless result |
| --- | --- |
| Pinned DMG/CGB ROM/model endpoints | **28,009/28,009 exact**, unchanged against existing references |
| Instrumented quiet paths | **30/30 exact three-way comparisons**: DMG-B, native CGB-C, MGB, SGB1 and SGB2 with instruction trace off/on against accepted debugger tree; guest/PCM/LCD/counts and diagnostic hashes |
| MGB acceptance | **66/66**, synthetic core/worker and five BGB serial transfers |
| SGB1 and SGB2 acceptance | **132/132** total (66 each), including both startup-divider references per model and synthetic command/controller/link/RTC checks |
| Camera album export | **3 synthetic groups** plus independent PNG decoding |
| Debugger workflow | **2 synthetic groups** (core and frontend worker) |
| Mobile Adapter interoperability | **9 synthetic groups** (endpoint syntax, redirect/direct modes, hostname and IPv6 BGB/IR including fallback) |
| Mobile Adapter EEPROM, mail trace, packet boundaries | **10, 3 and 3 process runs passed**, respectively |
| Mobile Adapter RTC comparisons | **3/3 exact detached/attached hardware-state pairs** (MBC3, HuC3, TAMA5) |
| Printer and IR RTC comparisons | **6/6 and 2/2 exact** pairs, respectively |
| Existing Camera capture, SGB controllers, printer, IR, and cheats | **PASS** |

A fresh GCC headless build of the 1.5.0 version-bumped release
preparation tree reran all 1,992 fixture cases and reproduced the
accepted feature snapshot's ordered JSON report exactly (including
dot counts and known-failure bytes). All 52 existing release-automation
unit tests passed. The version selector accepts both `Verify release
1.5.0` and `Release 1.5.0`; the generated header defines version string
1.5.0 and numeric Windows resource version 1.5.0.0. Native package
generation and installed-version inspection are separate checks.

Confirmed SGB1/SGB2 identity and startup timing with WHICHBOOT and 
reported success for all Windows feature regressions. On the final 
Mobile Adapter build, a real local REON Mobile Trainer session 
using `localhost` yielded a complete 1,449-event trace with no dropped 
events. All 252 protocol replies completed, seven TCP connections were
established and closed (HTTP four, SMTP one, POP3 two), and the three 
multiline POP3 responses (two TOP, one RETR) terminated correctly. 
The final DELE and QUIT succeeded. There were no protocol errors, socket 
failures, exhausted checksum retries or serial console fallback events; 
all inactivity resets occurred while offline with no sockets. 
The previously suspected console signature was traced
to earlier console output, not a new dropout during that run. The
documented REON Date-header server correction remains applicable.
This does not establish direct-mode interoperability with every server
or a fresh Net de Get minigame download test.

The original local reference files remain unchanged, compressed under
`reference/`; added feature-specific C++ harnesses belong in `harness/`.
The standard CI fixture count remains 1,992, distinct from the separate
28,009-differential-endpoint audit and additional model/feature probes.
Stage-local pending platform tests below reflect their original timing;
the maintainer's final Windows acceptance is summarized here. The
detailed native Windows endpoint/rescore files were not supplied here.
Fresh tagged Windows x86/x64 and Linux amd64 packaging and installed
desktop checks remain required before publication. No physical-hardware
or full SNES-side accuracy claims are made.

### 1.4.0 release verification — 30 December 2026

The final feature snapshot includes camera input, SGB2 and extended
controller support, MMM01, MBC6, TAMA5, Nintendo Power GB Memory with
automatic map inference, Mobile Adapter GB (configuration EEPROM and
protocol diagnostics), the REON compatibility documentation, and Game
Genie/GameShark. The maintainer reported all Windows regression tests
passed after verifying both cheat engines in Super Mario Land (World).
The detailed Windows endpoint/rescore report was not supplied here, so
the counts below describe independently executed Linux headless checks
of the pre-version-bump feature snapshot, not an additional Windows run.

| Suite | Passed | Known failures | Unexpected | Unexpected passes |
| --- | ---: | ---: | ---: | ---: |
| AGE | 57 | 0 | 0 | 0 |
| GBMicrotest | 960 | 4 | 0 | 0 |
| Mooneye | 651 | 0 | 0 | 0 |
| SameSuite | 320 | 0 | 0 | 0 |
| **Total** | **1,988** | **4** | **0** | **0** |

The ordered 1,992-case result matches the preceding Mobile Adapter
trace snapshot exactly with cheats disabled. The known failures remain
unchanged (see the historical fixture matrix below).

| Focused comparison | Linux headless result |
| --- | --- |
| Instrumented quiet-path comparison (DMG-B, native CGB-C and SGB2; diagnostic windows open/closed) | **18/18 exact** including PPU/APU quiet counts and state/audio/video hashes |
| RTC hardware-state comparison against preceding snapshot (MBC3, HuC3 and TAMA5, adapter detached/attached) | **6/6 exact** |
| Synthetic cheat audit, core and frontend worker | **2/2 passed** (decoding, ROM comparison, mapped/banked RAM, RTC exclusion, persistence, reset, state load, rewind and link guards) |
| BGB 1.4 local TCP protocol peer | **PASS** (startup before ROM, pause directions, Preferences, printer after disconnect) |
| Mobile Adapter mail diagnostic audit | **3/3 passed** (observer, trace off, trace on) |

On Windows the maintainer also reported successful individual feature
tests during development, including a working SGB-enhanced game,
MMM01/MBC6 cartridges, TAMA5 RTC restart, automatic GB Memory mapping,
Pokémon Crystal adapter detection, REON catalogue access from Net de Get,
and Mobile Trainer browsing/sending/receiving mail with the documented
server-side Date-header correction. Catalogue access is not a successful
minigame download test. The tests do not establish physical-cartridge
accuracy or compatibility with every replacement service.

The following feature-specific development sections preserve the
results and qualifications recorded at each implementation stage. Later
Windows verification is summarized here; stage-local statements about
tests not yet performed are historical. The 1.3.0 full Linux replay
below remains a separate historical result; a fresh 28,009-endpoint
Linux replay was not performed for this release preparation.
Tagged build/fixture/packaging verification on Windows x86/x64 and Linux
amd64 remains the responsibility of the release-infrastructure workflow.

### 1.3.0 release regression — 29 December 2026

The final pre-version-bump 1.3.0 candidate, including the SDL_GPU default
and styled SDL_Renderer fallback, was freshly built and exercised against
the pinned 1.1.0 release-audit references. All 4,547 input hashes matched.
The Linux run used GCC 14.2.0/C++20 with test-only SDL3/ImGui stubs;
the maintainer also ran the full audit, rescoring, printer and infrared
checks natively on Windows with passing results. No baseline, expected
failure or production code was changed by the audit.

| Comparison | Matching / exercised | Differences |
| --- | ---: | ---: |
| ROM/model endpoints | **28,009/28,009** | 0 |
| Numeric reference scores | **19,789/19,789** | 0 |
| Media (image/audio) reference scores | **2,305/2,305** | 0 |
| Register selection | **167/167** | 0 |
| AGE images | **24/24** | 0 |

The endpoint manifest contains 27,875 distinct ROM/model configurations
and 134 additional longer-budget comparisons. The per-model breakdown
includes native and compatibility configurations on physical CGB:

| Model | Unique ROM/model configurations | Matching endpoints (including longer budgets) |
| --- | ---: | ---: |
| DMG-0 | 316 | 327/327 |
| DMG-A | 316 | 327/327 |
| DMG-B | 2,728 | 2,739/2,739 |
| DMG-C | 848 | 859/859 |
| CGB-0 | 3,936 | 3,951/3,951 |
| CGB-A | 3,936 | 3,951/3,951 |
| CGB-B | 3,936 | 3,951/3,951 |
| CGB-C | 3,953 | 3,968/3,968 |
| CGB-D | 3,953 | 3,968/3,968 |
| CGB-E | 3,953 | 3,968/3,968 |
| **Total** | **27,875** | **28,009/28,009** |

The mode and suite coverage and hardware-reference denominators are the
same as the pinned 1.1.0 audit below. All endpoint fingerprints and the
full ordered independent reference reports matched exactly, including
recorded mismatches. Rescoring overlaps the endpoint corpus; these counts
must not be added together as individual passing tests. The Gambatte
numeric/image/audio reference scores are unchanged; other recorded
reference selections are retained with their original interpretation.

#### Release-infrastructure fixtures

The separate [release-infrastructure branch](https://github.com/oppernerd/GoodBoy/tree/release-infrastructure)
contains a pinned redistributable ROM subset and regression runner. The
1.3.0 candidate was tested locally against this subset using the headless
harness:

| Suite | Passed | Known failures | Unexpected | Unexpected passes |
| --- | ---: | ---: | ---: | ---: |
| AGE | 57 | 0 | 0 | 0 |
| GBMicrotest | 960 | 4 | 0 | 0 |
| Mooneye | 651 | 0 | 0 | 0 |
| SameSuite | 320 | 0 | 0 | 0 |
| **Total** | **1,988** | **4** | **0** | **0** |

The two documented GBMicrotest discrepancies (`halt_op_dupe_delay` and
`stat_write_glitch_l154_d`) on DMG-B and DMG-C retain their expected
failure bytes. The release workflow runs these same 1,992 cases on Windows
x86, Windows x64 and Linux amd64 before packaging the selected source tag.
This local result is not an assertion that the final tag's CI jobs have
already run. The subset is not a substitute for the full local audit.

#### 1.3.0 focused integration checks

| Test | Result |
| --- | --- |
| Game Boy Printer protocol/PNG, frontend lifecycle and RTC preservation | **8/8 groups** (14 process runs) |
| Network infrared timing/mixed models, ROM pulses, bidirectional pause and link/RTC isolation | **8/8 groups** (18 process runs) |
| MBC3/HuC3 RTC with printer attached on DMG-B, CGB-B and CGB-E | **6/6 exact hardware-state comparisons** |
| MBC3/HuC3 RTC offline versus connected IR peer | **2/2 exact hardware-state comparisons** |
| PPU/APU quiet paths at 1× and 16× (22 model/mode combinations, diagnostics opened/closed) | **176/176** |
| Instrumented PPU and raw APU quiet-path activity after diagnostics close (DMG-B and CGB-E, including double speed) | **PASS** |
| Local BGB 1.4 protocol peer: connect before ROM load, both pause directions, Preferences, offline-tool and printer/IR exclusion | **PASS** |
| Windows native full reference replay and rescoring, printer and infrared | **PASS** — maintainer verified |

The printer and IR RTC comparisons are included in their respective
group counts, not additional groups. The maintainer also exercised
printer output and a game high-score exchange over infrared on Windows.
The maintainer previously verified native Windows and Linux builds,
including the CPU and memory debuggers on both, the SDL_GPU path on
Windows and the Linux compatibility path. Linux MIME icons were
verified in WSL. The full local regression itself is headless. Neither the
new protocol-peer test nor the fixture runner is a fresh live test with the
BGB application. See [recorded serial network verification](#recorded-serial-network-verification)
for the last live BGB date. Final tagged packages and physical-hardware
behavior require separate verification.

### 1.1.0 release regression — 28 December 2026

The final 1.1.0 source was compared with the tagged 1.0.0 release in a
fresh headless GCC/C++20 audit. It exercised the supplied v7.0 ROMs,
513 GBMicrotest sources rebuilt with the supplied WLA-DX 10.9a checkout,
78 SameSuite and 50 AGE sources rebuilt with RGBDS 1.0.4. The comparison
is independent of the historical manifests below.

| Operating mode | ROM/model configurations | Matching endpoints |
| --- | ---: | ---: |
| Physical DMG (0/A/B/C) | 4,208 | 4,208 |
| CGB monochrome compatibility | 1,965 | 1,965 |
| Native CGB (0/A/B/C/D/E) | 21,702 | 21,702 |
| **Total** | **27,875** | **27,875** |

| Suite | Matching / exercised |
| --- | ---: |
| Gambatte hardware (including image-labelled ROMs) | **21,992/21,992** |
| Mooneye standard / Wilbertpol | **1,150/1,150** / **1,210/1,210** |
| GBMicrotest, source-built (DMG-B/C) | **1,026/1,026** |
| SameSuite, v7 / source-built | **488/488** / **469/469** |
| AGE, v7 / source-built | **338/338** / **286/286** |
| Blargg | **400/400** |
| Mealybug Tearoom | **338/338** |
| Other ROMs (Scribbltests, Little Things GB, Turtle, MBC3 Tester, RTC3test, Bully, both acid2 tests, acid-hell and Strikethrough) | **178/178** |

The test harness bypassed host pacing only, and compared CPU registers,
main memory, VRAM bank 1, execution status, the last published LCD frame
and native PCM buffer at matching terminal markers or bounded guest-clock
endpoints. Extended register runs were used for long tests; 28,009 paired
executions include 134 longer-budget repeats. This is a stability matrix,
not a new hardware-accuracy percentage. Some tests have manual or
model-specific oracles, and bounded endpoints do not establish that a
long-running test completed.

| Independently re-scored reference selection | Matching / exercised |
| --- | ---: |
| Gambatte numeric | **19,703/19,789** |
| Gambatte images | **1,253/1,321** |
| Gambatte audio activity | **788/875** |
| SameSuite APU v7, raw / suffix-eligible | **314/420** / **310/386** |
| SameSuite APU, unmodified RGBDS 1.0.4, raw / suffix-eligible | **287/420** / **286/386** |
| AGE named register / image references | **95/95** / **24/24** |
| Mealybug named reference images | **71/71** |
| dmg-acid2 / cgb-acid2 | **10/10** / **6/6** |
| cgb-acid-hell | **5/6** |
| Strikethrough | **10/10** |
| Bully | **5/6** |
| GBMicrotest, scored DMG-B / DMG-C | **481/483** / **481/483** |
| Wilbertpol, DMG-B | **95/95** |

The per-model Gambatte and SameSuite matrices below reproduce their
previous results exactly. The two GBMicrotest failures remain the known
oracle discrepancies; 30 manual ROMs per model are unscored. The remaining
historical reference selections, including the original combined core
score and Blargg's standalone/combined-ROM verdicts, are retained as
recorded reference results with fresh paired stability coverage, not
advertised as newly re-scored completion verdicts.

| Release feature regression | Result |
| --- | --- |
| Save-state replay (all 22 model/mode combinations, diagnostics on/off) | **132/132** |
| Fast-forward at 1×, 2× and 16×, including RTC and diagnostics | **176/176** configurations |
| Instrumented PPU/APU quiet-path comparisons at 1× and 16×, runtime diagnostics opened/closed | **176/176** |
| MBC3/HuC3 RTC save-state policy | **2/2** |
| State slots, ROM validation, configuration/toasts, drag/drop, About | **5/5** focused probes |
| BGB-compatible TCP peer, pause/resume, frame step and fast-forward/link exclusion | **PASS** |
| GoodBoy ↔ BGB on Windows | **PASS** — maintainer verified 28 December 2026 |

The final headless build used SDL3/ImGui test stubs; the native Windows
frontend and live BGB interoperability were verified by the maintainer,
not by this headless runner. Fresh physical hardware, native Linux GUI
and physical controller measurements were not part of this audit.

### Hardware-reference baseline (27 December 2026)

The historical source-built and integrated-regression selections below
retain their original denominators.

| Supplied v7 selection | Matching / exercised | Notes |
| --- | ---: | --- |
| Mooneye standard | **891/891** | Extended register-test budget |
| Wilbertpol, original selection | 180/186 | Six shared CGB-C LY/LYC expectations |
| Wilbertpol, provisional D/E selection | **192/192** | Alternative selection; not additive |
| AGE registers / images | **95/95** / **24/24** | Eligible selections |
| Mealybug Tearoom | **71/71** | Model-labelled images |
| SameSuite, selected core | **115/115** | Overlaps expanded APU run |
| dmg-acid2 / cgb-acid2 | **10/10** / **6/6** | Exact images |
| cgb-acid-hell | 5/6 | Shared image; CGB-D differs by 176 pixels |
| **Core, original selection** | **1,397/1,404** | Six raw failures, one image difference, no timeouts |
| **Core, provisional D/E selection** | **1,409/1,410** | One image difference, no timeouts |
| Blargg | **79/80** | Standalone OAM timing defect covered by passing combined ROM |
| Gambatte numeric | **19,703/19,789** | 86 raw differences against shared references |
| Gambatte images | 1,253/1,321 | Exact image comparisons |
| Gambatte audio activity | 788/875 | Activity, not waveform equality |
| SameSuite APU (raw) | 314/420 | Includes other-revision suffixes |
| SameSuite APU (suffix-eligible) | **310/386** | Timing-compatible v7 / explicit-LDH build |
| Scribbltests | **50/50 scored** | 30 manual configurations unscored |
| Little Things GB / Turtle | **20/20** / **20/20** | Recorded selections |
| Strikethrough | **10/10** | Exact images |
| BullyGB | 5/6 | CGB-0 launch DIV expectation |

### Current per-model matrix (reproduced 29 December 2026)

| Model | Gambatte numeric | Gambatte images | Gambatte audio | SameSuite APU, raw | SameSuite APU, eligible |
| --- | ---: | ---: | ---: | ---: | ---: |
| DMG-B | **1,651/1,651** | **133/133** | **89/89** | — | — |
| CGB-0 | 3,006/3,023 | 195/198 | 122/131 | 43/70 | 43/67 |
| CGB-A | 3,013/3,023 | 195/198 | **131/131** | 63/70 | 59/63 |
| CGB-B | 3,013/3,023 | 195/198 | **131/131** | 43/70 | 43/67 |
| CGB-C | **3,023/3,023** | 195/198 | **131/131** | 39/70 | 39/63 |
| CGB-D | 3,016/3,023 | 170/198 | 92/131 | 63/70 | **63/63** |
| CGB-E | 2,981/3,023 | 170/198 | 92/131 | 63/70 | **63/63** |
| **Total** | **19,703/19,789** | **1,253/1,321** | **788/875** | **314/420** | **310/386** |

The complete 19,789-case v7 numeric selection retains the prior actual
values and verdicts, including the earlier 6,945 paired comparisons and
12,844 additional patched-source runs. The 875 audio and 1,321 image
results are unchanged in the 1.3.0 rescoring; the recorded SameSuite
scores retain their historical denominators with fresh endpoint replay.
All 95 former short-budget timeouts complete within 32,000,000 base dots;
the separate provisional D/E Wilbertpol selection is not added to the
original raw selection.

The 76 remaining suffix-eligible SameSuite failures on early CGB are
also reproduced by SameBoy (60 exact result arrays). The unmodified
RGBDS 1.0.4 rebuild separately scores 287/420 raw and 286/386 eligible;
the explicit-LDH build matches v7. Raw cross-revision mismatches are
not silently counted as passes. Revision-specific hardware evidence
is needed before further timing changes.

## Building and running

GoodBoy uses CMake on all supported desktop platforms. Build with a
C++20 compiler, a C compiler and CMake 3.16 or later. An installed SDL3
package compatible with version 3.2 or newer is used if available;
otherwise CMake downloads and builds pinned SDL3 3.4.0 automatically.
See [README.md](README.md#getting-started) for platform requirements.

From the repository root, using a single-configuration generator on Linux:

```sh
cmake -S . -B build
cmake --build build --parallel
./build/GoodBoy -rom "/path/to/test.gb" -model dmg
```

Release is the default when no build type is specified. To test a Debug
build, configure a separate directory with `-DCMAKE_BUILD_TYPE=Debug`.

On Windows, generate a Visual Studio 2022 solution with CMake (3.21+):

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release --parallel
.\build\Release\GoodBoy.exe -rom "C:\path\to\test.gb" -model dmg
```

For Debug, use `cmake --build build --config Debug` and the executable in
the Debug configuration's output directory. With a multi-configuration
generator, choose the configuration at build time, not with
`CMAKE_BUILD_TYPE`. CMake also places the linked SDL3 DLL beside the Windows
executable when using shared SDL3. On Linux you may instead test an
installed executable with `GoodBoy -rom /path/to/test.gb`.

Select a test ROM with the file chooser or pass `-rom PATH`. Default joypad
controls are A and S for Game Boy A and B, Enter for Start, Space for Select,
and the arrow keys for the D-pad. Use disposable copies of cartridge ROMs
and their saves for persistence or mapper tests. For ordinary test ROMs,
omit `-bgb-listen` and `-bgb-connect` to disable the BGB link.

The production source is source-only: test ROMs, reference outputs and
harnesses are not bundled on `master` or in its release archives. Obtain
full-audit inputs from the upstream projects listed below. The desktop
executable has no general headless test-runner switch. Automated checks
require an external harness or core instrumentation. The isolated
[release-infrastructure branch](https://github.com/oppernerd/GoodBoy/tree/release-infrastructure)
provides the smaller CMake/CTest fixture runner; see its
[regression instructions](https://github.com/oppernerd/GoodBoy/blob/release-infrastructure/tests/README.md).
The full local release-audit kit is separate from those fixtures. The procedures and result conventions below apply
also to manual checks where the suite exposes a visible result. Do not
assume that a desktop run and a headless run exercise the same host audio,
pacing or persistence paths.

### Model selection for tests

Always select the physical model explicitly for a reproducible test run.
A cartridge's header is not a hardware test eligibility declaration.

```sh
./build/GoodBoy -rom "/path/to/dmg-test.gb" -model dmg-b
./build/GoodBoy -rom "/path/to/dmg-test.gb" -model dmg-0
./build/GoodBoy -rom "/path/to/dmg-test.gb" -model dmg-c
./build/GoodBoy -rom "/path/to/cgb-test.gbc" -model cgb-c
./build/GoodBoy -rom "/path/to/cgb-test.gbc" -model cgb-e
./build/GoodBoy -rom "/path/to/dmg-mode-test.gb" -model cgb-b
```

Use `dmg-0`, `dmg-a`, `dmg-b` or `dmg-c` to label the four physical
DMG revisions; `dmg` aliases DMG-B. Do not treat identical emulator
results as evidence that the physical revisions behave identically.
For revision-tagged tests, retain separate per-revision results and
exclude non-eligible hardware from the matching-model denominator.
The published DMG-B totals below remain DMG-B results only.

Revision-specific DMG checks (not a complete independent suite for every chip):

| Physical model | Matching hardware reference | Result |
| --- | --- | --- |
| DMG-0 | Mooneye `boot_div-dmg0`, `boot_hwio-dmg0`, `boot_regs-dmg0` | **3/3**; distinct launch-firmware handoff |
| DMG-A/B/C | Four Mooneye DMG-ABC boot DIV, HWIO, registers and serial startup alignment tests | 4/4 on each |
| DMG-C | AGE register tests | **11/11** |
| DMG-C | AGE visual tests | **3/3** |

With DMG-0 selected, all 93 selected Mooneye configurations passed
(3 explicitly tagged DMG-0 tests and 90 shared DMG-path probes). This
is not an independent hardware claim for every shared timing test.

### DMG-C AGE timing

The two mismatches against DMG-C hardware references are corrected
when `-model dmg-c` is selected. All **14/14 matching AGE cases** (11
register and 3 visual) pass. All four shared DMG-ABC boot cases also
pass, for **18/18** direct checks in the current revision. An additional
760 DMG-C executions (513 GBMicrotest, 94 Mooneye, 85 Gambatte, 44
Blargg, 24 Mealybug) retain the preceding revision's verdicts,
framebuffer, state and PCM comparisons. Of these executions, 727 pass,
30 are manual, two retain previously investigated GBMicrotest oracle
disagreements, and one standalone Blargg OAM case is incomplete.
These are shared-path comparisons, not 760 independent DMG-C silicon
references.

* `oam-write-dmgC`: the original core differed in four of the 480
  measured bytes, all in the same OAM byte at a CPU-to-parser handoff
  (SCX 0 through 3). The DMG-B netlist reproduced all eight FE01 values in
  reduced probes (`81 81 81 81 00 00 00 00`). A fully initialized
  SCX2 probe also matched the complete twelve-byte DMG-B row. The DMG-C projection retains earlier columns of the
  non-addressed SRAM bank during the overlapping row transfer; this is
  inferred from ROM results, not measured on a DMG-C netlist.
* `m3-bg-bgp`: only pixel (0,9) and (0,21) differed. A reduced DMG-B
  netlist probe reads black on the first ST pixel in both relevant
  apertures. The DMG-C reference is white. In the DMG-C path the first
  ST sample observes live BGP rather than the transient OR decode.
  The remaining pixels, OBJ palette path and DMG-B behavior are retained.

Neither the DMG-B netlist nor Gambatte is independently a DMG-C silicon
model. The DMG-C corrections reproduce the available DMG-C hardware
references; they should not be read as a complete description of changes
across every physical DMG-C chip or SRAM delay condition. The standard
DMG-B broad-test results below intentionally retain the two cross-revision
AGE mismatches.

### DMG-A/B/C header-dependent AF handoff

The shared later DMG bootstrap finishes the header checksum verification
with an ADD at `$00F9`, adding the stored byte at `$014D` to the
accumulator's additive inverse of that byte. With a valid header the
result is zero (Z set, N clear). Carry is set if the checksum is nonzero;
half-carry is set if its low nibble is nonzero. The subsequent load of
A=`01` and boot-ROM unmap preserve all four flags.

| Header checksum | AF at cartridge entry |
| --- | --- |
| `00` | `0180` |
| `10`, `20`, ..., `F0` | `0190` |
| All other values | `01B0` |

This also corrects the nonzero multiples-of-16 case, rather than only
special-casing zero. Gambatte's skip-boot path unconditionally initializes
F to `B0`, but its execution of the original DMG boot ROM reproduces all
three cases. An exhaustive 256-value valid-header sweep through the
original later boot ROM in Gambatte matched GoodBoy on DMG-A/B/C for
all 768 model/checksum combinations. The original DMG-0 launch firmware
has a different final flag-producing sequence and retains AF=`0100`
for all 256 checksum values. The recorded cartridge-entry timing was
constant within each firmware (23,440,324 T-clocks for later DMG and
24,844,328 for DMG-0, in Gambatte). CGB initialization is
unchanged in native and compatibility modes. GoodBoy continues to skip
boot firmware and does not add header validation: the formula assumes a
valid checksum; a corrupt header has no authentic successful boot handoff.

The full regression for this correction retained all 35,974 recorded
configurations from the preceding DMG-C AGE revision; the 93 DMG-0 and
760 shared-path DMG-C comparisons were also unchanged. All twelve shared
DMG-A/B/C boot test configurations and all fourteen DMG-C AGE tests pass.

### Post-boot HRAM and WRAM projection

The original DMG-0, standard DMG, CGB-0, standard CGB and CGB-E firmware
images were independently executed in Gambatte. Seeding the physical
RAM with both `55` and `AA` before execution separates deterministic
firmware writes from SRAM power-up contents. At PC=`0100` the DMG
firmware has written only HRAM `FFFA..FFFD` (a saved BC and remaining
CALL address); it has written no WRAM. All untouched bytes are left
under the existing cold-power policy, not assigned a purported
universal hardware power-up value.

The CGB firmware writes `FF80..FFAF` (cartridge header logo) and
`FFF2..FFFD` (stack residues). The latter includes a different return
address for native mode, ordinary compatibility mode and the two
compatibility logo-restoration paths. Every CGB firmware examined
clears physical WRAM bank 2, then uses it as a palette workspace. It
leaves all seven other WRAM banks untouched. Native and compatibility
firmware runs with the same header selection agree on bank 2.

| Offset in physical bank 2 | Firmware residue |
| --- | --- |
| `000`, `008`, `00B` | Title checksum, selected palette index, palette flags |
| `006`, `009` | Additional staging copies on CGB-0 only |
| `840..87F` | 32 white RGB555 colors at the end of the animation |
| `900..959` | Thirty flag-selected palette offset triplets |
| `A00..CFF` | Expanded palette workspace (96 eight-byte windows) |
| Remaining bytes | Cleared to zero by firmware |

The 90-byte triplet table and overlapping palette byte windows were
reconstructed from cartridge-entry SRAM observations; they are used
only to compute this functional state, without running or including
any boot ROM. The last six expanded windows use zero offsets after
the 90-byte triplet table. The CGB-E firmware agrees with the standard
CGB firmware on the full defined RAM contents for the verified
headers; CGB-0 differs by the two staging slots. The existing
`cgb_boot_profile_for()` supplies the title/licensee-dependent fields.
The post-boot projection does not add a branch to a memory access.

The direct two-seed firmware experiment covered 420 CGB boots over
70 header combinations and three original CGB firmwares. The skip-boot
implementation matches all firmware-written bytes on 424 tested
GoodBoy configurations (70 each of the six CGB models and the four
DMG models); all untouched bytes match the preceding implementation.
Companion Gambatte skip-boot runs confirm that its default snapshot
matches the ordinary CGB native palette workspace but does not
represent the title-dependent variants or the compatibility-specific
stack residues. No new claim is made about arbitrary physical SRAM
contents before any firmware writes.

An additional 1,746 CGB firmware comparisons exercised every title
checksum in both operating modes, duplicate-table fourth letters and
uploaded cartridge headers; every firmware-written RAM byte matched.
In 363 paired timing/stress comparisons of the complete backing memory
and the final CPU, clock-domain, framebuffer and PCM state, all
remaining memory-byte differences are the exact original boot residue;
no propagated differences were observed. The 786 dedicated paired APU
comparisons retain their complete PCM and partial-buffer hashes.
The original standard CGB and CGB-E firmware also independently confirm
the alternating wave RAM pattern in the preceding APU correction.

The full 35,974-comparison regression against the settled-APU revision
retained all outcomes; the additional 93 DMG-0, 760 DMG-C shared-path
and 18 DMG-C boot/AGE comparisons also retained their results. Global
RAM hashes may differ because the deterministic boot residues now exist;
no oracle expectation was changed.

### Post-boot VRAM, OAM and CGB compatibility colorization

Executing the five original DMG-0, standard DMG, CGB-0, standard CGB
and CGB-E firmware dumps in Gambatte from two different initial
VRAM/OAM seeds established that every firmware-defined byte matches
GoodBoy in 280 model/header configurations (560 boot runs).
Both DMG boot ROMs initialize all 8 KiB VRAM but do not write OAM.
All three CGB boot ROMs initialize both 8 KiB VRAM banks and all 160
primary OAM bytes in native and compatibility modes. No firmware
writes to auxiliary OAM at FEA0–FEFF were observed. Untouched SRAM
is not treated as a measured power-up pattern.

The CGB boot firmware installs 24 bytes of RGB555 palette data in
compatibility mode: OBJ0, OBJ1 and BG0, in that order. The earlier WRAM
projection already reconstructs the expanded table at DA00 in
physical bank 2; the selected triplet is at DA00 + 24 × the palette
index stored at D008. Direct comparison with SameBoy executing the
three original CGB boot ROMs matched all 105 tested compatibility
model/header configurations (two distinct palette-RAM seeds each).
The selection accounts for the title checksum, licensee and collision
disambiguators.

The PPU initializes palette RAM from that same table, caches its
three four-color banks, and maps the resolved BGP/OBP shade to RGB555
at the existing LCD output aperture. Compatibility mode now has its
own extended fused BG drawing path, distinct from physical DMG's
fetch timing. Certified aligned quiet windows preserve CGB master-clock
map/plane read apertures and FIFO/latch order; the fused path processes
chunks of at most eight pixels, omitting only idle fetch phases.
A combined shade/RGB555 cache is refreshed on BGP/OBP writes and the
compatibility palette resolver is specialized at scheduler dispatch.
Live palette transitions retain the original scalar resolver.
Scan/blanking quiet intervals are unchanged. Palette data stays locked
in compatibility mode. The monochrome shade buffer remains available
for timing tests, native CGB colors are unchanged, and physical DMG
models never load or use CGB title-selected palettes.

| Exact RGB hardware-reference selection (compatibility mode) | Result |
| --- | ---: |
| Mealybug, CGB-C/D model-labelled images | 47/47 |
| AGE, model-labelled NCM images | 9/9 |
| dmg-acid2, all six CGB models | 6/6 |
| **Total** | **62/62** |

The comparisons use the existing hardware reference RGB conversion
and score every one of the 23,040 pixels without shade normalization.
A separate **630/630** RGB555 comparison against SameBoy executing
the original CGB firmware uses 35 header cases, three scenes
(permuted BGP/OBJ mapping, disabled BG and window), and each of the
six CGB models; 105/105 per model, no differing pixels. All six
models use their respective original firmware family to select the
colors. Six distinct palette triplets are covered by these headers;
this is not an exhaustive manual palette-selection test.

A test-only fused-draw counter and scalar control build verify 36/36
identical frames and final state across the four physical DMG models
(three header choices × three scenes per model). The enabled run
executed 4,822,566 fused spans, the control executed none. That
historical check concerns the physical DMG path only. The CGB
compatibility scheduler now has its own distinct fused implementation.
All 675 compatibility-specific cases matched the archived reference for
each of the seven initial optimization combinations and four refined
fused combinations (7,425 candidate-case comparisons). The official
extended all-three implementation subsequently matched the preceding
revision in all 25,148 full regression comparisons, including the
native CGB and physical DMG paths. The original hardware-expectation
scores remain unchanged.

The boot animation and manual button-selected boot palettes are not
implemented; no firmware binary is bundled.

### Final post-boot I/O handoff audit

Guest diagnostic ROMs read the complete FF00–FF7F I/O range and IE
(FFFF), then use separate probes to repeatedly read DIV, LY, STAT,
NR52, PCM12, PCM34, IF, SC and RP after cartridge entry. The repeated
reads sample the initial transitions, not only an instantaneous
emulator register snapshot. Each probe executes the same cartridge
instructions after GoodBoy's reconstructed handoff and after original
boot ROM execution in Gambatte and SameBoy. The audit uses the
original five supplied firmware dumps. SameBoy's DMG-B model is used
for the DMG-0 firmware replay; the two reference cores are not
independent silicon models for every DMG revision.

| Audit category | Comparisons |
| --- | ---: |
| Model/mode configurations (DMG-0/B and six CGB models in both modes) | 14 |
| Probe configurations | 140 |
| Total guest-visible reads | 17,934 |
| Reads where both reference cores agree | 16,971 |
| GoodBoy matching those agreed reads | **16,971/16,971** |
| Reads where the reference cores differ | 963 |
| GoodBoy matches at least one of the differing references | 931 |
| Matches neither reference (untouched DMG wave RAM) | 32 |

The remaining reference disagreements are uninitialized DMG or
CGB-0 wave RAM, native CGB SC bit 1 (SameBoy initializes SC to 7Eh),
native OBPD readback of an unwritten palette byte, isolated STAT
read-aperture differences, and CGB-E RP bit 4 (Gambatte lacks the
revision-specific read mask). GoodBoy agrees with at least one of
the two references for each of these except the two sets of sixteen
DMG wave RAM bytes, which are not guaranteed firmware-defined values.
The existing model-aware boot, DMA, timer and PPU hardware-reference
tests are unchanged. DMG-A and DMG-C additionally match all ten
DMG-B probes in separate runs; this is a shared-path check, not a
new independent physical DMG-A/C measurement.

No additional deterministic post-boot discrepancy was established.
The original firmware's button-dependent branches, untouched
power-up SRAM and analog chip variation are distinct from a
no-input cartridge-entry snapshot. The CGB-0 APU differences are
examined separately in
[CGB-0 initial APU timing and original firmware](#cgb-0-initial-apu-timing-and-original-firmware).

### Post-boot wave RAM and analog APU state

Independent replay of the original CGB-0 firmware in Gambatte and
SameBoy established that it does **not** initialize wave RAM. Three
preloaded patterns survived to cartridge entry in Gambatte (native
mode), as did three patterns in SameBoy in each of native and
compatibility mode. The correct distinction is therefore firmware
behavior, not a guaranteed RAM power-up value on every physical unit.
GoodBoy uses the deterministic all-zero cold-power seed for CGB-0 in
both modes. CGB-A through E retain the alternating `00 FF` boot pattern;
DMG wave RAM and its same-process reload preservation are unchanged.

The original boot chime ends with a powered, routed CH1 DAC (digital
sample zero, NR12=`F3`, NR50=`77`, NR51=`F3`). The existing GoodBoy
analog model maps that to +1 at the DAC and +0.25 at each stereo mixer
output. Replaying both original DMG boot ROMs in the GoodBoy test
harness produced capacitor and mixer levels of +0.25, and a powered
CH1 DAC with the decay counter fully refreshed. Original CGB-0 firmware
replay in SameBoy confirmed the zero sample and active, powered CH1 in
both operating modes. The analog values are normalized model values,
not a measurement of voltage on physical CGB hardware.

`apu_reset()` now initializes both high-pass capacitors, the DAC and
cached analog mixer output to that settled level. Its cache key is
still invalid, so subsequent writes and debug-mute settings are
processed normally. The host resampling epoch and low-pass history
start fresh, without generating the omitted boot audio. No timing,
quiet-interval, filter-integration, cache hot path or resampler code
changes were needed.

A diagnostic idle cartridge was run for 140,448 clocks on DMG-0/A/B/C
and each of CGB-0/A/B/C/D/E in native and compatibility mode. Across
all 16 configurations, the captured PCM peak fell from 0.245867148
(normalized full scale) to exactly zero; all produced the same 1,600
stereo frames. All 128 initial I/O readbacks are unchanged except
`FF31, FF33, ..., FF3F` on CGB-0, now zero rather than FF. Same-process
model changes preserve the original DMG wave contents. This is an
intentional analog-output correction; exact audio hashes from the
previous zero-capacitor initializer are not expected to match.

### DMG-0 post-boot verification

The launch firmware was replayed without generating a recording, using
a temporary boot mapping in the GoodBoy test harness and the boot-ROM
loaders in Gambatte and SameBoy. The three cores execute 24,844,328
T-clocks up to cartridge entry. GoodBoy's divider projection is
`182E`; the hardware timing fingerprint and the six Mooneye DIV
samples uniquely select that value on the established two-T-clock
alignment. GoodBoy's raster position (line 145, dot 92) agrees with
Gambatte's video-cycle coordinate. SameBoy's display state projects
to dot 100 in its own coordinate system. GoodBoy preserves STAT=$81
and starts with the launch firmware's logo layout (no trademark tile).

The CH1 oscillator, envelope, sweep and frame-sequencer initial
states are derived from replay through GoodBoy's existing DMG phase
implementation. They are model projections, not transistor-level
measurements on a DMG-CPU 0. Unspecified power-up SRAM remains
deterministic. Boot firmware execution is a diagnostic only; GoodBoy
continues to skip the boot ROM at normal cartridge load.

The available hardware-derived checks are the three Mooneye tests
above and [whichboot.gb](https://github.com/nitro2k01/whichboot.gb):
the initial CPU signature, LY/DIV timing and no-trademark logo
are all identified as DMG0. See also
[Pan Docs: Power-Up Sequence](https://gbdev.io/pandocs/Power_Up_Sequence.html).
The usual DMG-B totals remain unchanged, rather than relabeling them
as DMG-0 hardware results.

Use any of `cgb-0`, `cgb-a`, `cgb-b`, `cgb-c`, `cgb-d` and `cgb-e` for
the six physical revisions. `cgb` is an alias for CGB-C. With the default
`-compat auto`, CGB-capable headers enter native mode; DMG-only headers
enter CGB compatibility mode on a selected CGB. Most ROMs in the pinned
Mooneye set use DMG headers, even when exercising CGB compatibility-mode
hardware. Do not silently modify those headers to force native operation.

The compatibility overrides are for deliberate diagnostic or gameplay
experiments on Color hardware:

- `-compat force`: force compatibility mode and retain CGB boot A=11h.
- `-compat dmg`: force compatibility mode and set boot A=01h for software
  that branches on the boot identity. Other CGB state is unchanged.
- Both overrides require CGB hardware; `-model auto` selects CGB-C
  when either override is present. Neither overrides the physical model's
  timing, and neither is interchangeable with an explicit DMG model.
- CGB-only ROMs may not execute correctly in forced compatibility mode.
  Do not count resulting failures as normal native CGB failures.

Record the effective model, operating mode, initial register state and
ROM hash. In particular, boot-state tests exercise deterministic
post-boot initialization, not the execution of the Nintendo boot ROM
or the boot animation. Header-dependent CGB boot timing and title/licensee
paths matter for LY, DIV and other initial register readbacks. Do not
adjust running hardware timing to fix a post-boot discrepancy.

Use elapsed LCD dots or master periods as the wall-independent time budget.
There are 4,194,304 LCD dots or 8,388,608 CGB master periods per second,
even when the CPU runs at twice its normal frequency. Count guest CPU
T-edges separately. A nominal LCD frame is 70,224 dots; neither
speed switching nor host pacing should alter that conversion.

### Native desktop smoke test

In addition to hardware-oriented tests, build and launch the actual SDL3
frontend on each platform you intend to support. Substitute the path to
your own test ROM for the example below. On Linux, for example:

```sh
./build/GoodBoy -help
./build/GoodBoy -rom "/path/to/test ROM.gb"
./build/GoodBoy
```

Check that help exits without opening a window, that a direct ROM path
opens the correct game, and that launching without a ROM opens the empty
frontend. Select **Open ROM...** to open the native file chooser. Test
selection of a file whose name contains spaces and non-ASCII characters,
cancellation, and a missing ROM path. Confirm that cancelling leaves the
current session unchanged, invalid ROM paths do not replace a loaded
ROM, and valid ROMs load only once.

Exercise normal window presentation, input and audio on a real desktop.
Verify keyboard and gamepad bindings, including the Linux XDG user
configuration location documented in [README.md](README.md#controls).
Check that missing or invalid configuration sections leave the default
mappings in place. Use `goodboy.ini` on Windows or `goodboy.conf` elsewhere.
For custom SDL mappings, put a mapping under `[gamecontrollerdb]` or
import a separate database with `File = gamecontrollerdb.txt`, start
with an otherwise unrecognized joystick connected, and confirm the
controller is opened after SDL loads its GUID mapping. Verify later
hotplug, the current-platform filter, mapping overrides, optional-file
startup and UTF-8 BOM/CRLF handling. Verify that `[keyboard]` and
`[joypad]` overrides remain independent, including rumble and motion.
With the unified file absent, check the old standalone files still work;
with it present, check that stale standalone files are ignored. Close the
emulator cleanly and verify cartridge persistence using a
disposable ROM copy. If testing an installation on Linux, also run the
installed executable from a directory unrelated to the build or source
tree. Test both a build using an existing SDL3 installation and the pinned
automatic dependency path when changing the build system.

For release packaging, also verify the following on the native desktop:

- Check **Help → About** for renderer/driver, exercise the default GPU
  path and repeat with `--sdl-renderer`. Verify startup fallback on a
  platform without supported GPU/viewports (including Wayland). Open
  all four diagnostic windows independently, the printer preview and
  the Preferences/About/network dialogs. Check that menus and debugger
  controls do not leak input to the guest.
- Move and resize the main window, maximize it, restart, then restore
  it to normal size. Inspect `[options]` (`WindowX`, `WindowY`,
  `WindowMaximized`, normal dimensions) and `[debug_windows]` (`PPU`,
  `APU`, `CPU`, `Memory`) in the configuration. Move each viewer, close
  it and reopen after restarting. Check a secondary monitor with
  negative coordinates and a removed display. Wayland placement belongs
  to the compositor; invalid/off-screen positions must not strand windows.
- Enable a short `RewindSeconds` history, use the F7 hotkey and menu at
  2× and 16×, and verify muted output, stopping at the oldest frame,
  continuation from the restored state, pause behavior, memory edits,
  link exclusion and the RTC restore option. Test address breakpoints,
  instruction stepping and bank-selectable memory read/write watchpoints
  without affecting ordinary resume or frame advance.
- Attach the printer and test paper browsing/export. Connect two loaded
  IR-capable games and exchange data; check pause/resume and mutual
  exclusion with BGB and offline controls. For live BGB, use the steps
  in [serial and BGB link](#serial-and-bgb-link).
- Install the final Linux `.deb` on a compatible desktop and open `.gb`
  and `.gbc` from the file manager. Verify the application icon, both
  MIME icon families, license files, runtime library discovery and the
  fallback path. The package script checks the 12 ROM icon PNGs and MIME
  metadata against the selected source. A Vulkan loader is recommended,
  not mandatory. On Windows check both x86/x64 packages, their executable
  version, SDL runtime/license files and file associations.

For 1.5.0, also smoke-test MGB and both SGB hardware selections,
SGB startup identity/timing, Camera album viewing and PNG export,
debugger symbol loading and manual instruction trace export, and Mobile
Adapter attach/reset/disconnect with a trusted local replacement server
using an IPv4 address or `localhost`. Check hostname and IPv6 BGB/IR
connections on a host with IPv6 enabled. Retain the previous tests of
Camera source selection, extended controllers, persistent special
cartridges and cheat master-switch behavior. Save states/rewind and link
attachment should remain mutually guarded as documented. Verify that
Help → About and Windows executable File/Product version strings report
1.5.0 (numeric resource version 1.5.0.0); the Linux package version must
also be 1.5.0. Keep all user ROMs, private EEPROM, saves, maps, symbol
files and traces out of the packages.

The unified configuration update was exercised with SDL 3.4.0 on Linux.
The existing virtual-controller host-input harnesses passed 79 mapping
and 125 motion assertions with the legacy files, and 80 mapping plus
128 motion assertions with unified startup. An additional 11 startup
scenarios (153 assertions) verified defaults, malformed files, unrelated
sections, aliases, independent section rollback, legacy priority,
missing imports and absolute import paths. The actual frontend was
also compiled against SDL3 with GCC and ran Blargg's instruction timing
ROM to its Passed result in DMG, native CGB and CGB compatibility mode
using SDL dummy video/audio drivers. These host-input harnesses stub
graphics and guest input endpoints; this update did not rerun the full
hardware matrix or test a physical Windows/MSVC installation.

The custom mapping loader was tested using SDL 3.4.0 with 79
assertions. A standalone host-input harness compiled the current
`emulator_core.cpp` input functions verbatim with graphics and guest
hardware endpoints stubbed. It checked the startup loader, an initially
unmapped virtual joystick, ordinary mapped controllers, later hotplug,
keyboard/controller OR behavior and retention of MBC7 right-stick
sampling at the guest frame boundary. It also checked a UTF-8 BOM/CRLF
database, Linux XDG paths with spaces, a wrong-platform row, replacement
of an existing mapping and an ordinary `goodboy.pad` override. This
initial focused test did not rerun the full cartridge/hardware regression
suite or use a physical Windows controller. A subsequent integrated
regression replay did cover the hardware core; see
[latest integrated regression](#latest-integrated-regression).

The optional `MotionX`/`MotionY` settings were tested with SDL 3.4.0
using the same current production host-input harness. All 79 mapping
database checks remained unchanged, and 125 additional assertions passed:
V-Pad-like raw joystick to mapped left-stick tilt, independent physical
D-pad/button bindings, both axis polarities, mixed axes, the unchanged
radial dead zone and diagonal normalization, invalid/partial/duplicate
configuration rollback, missing selected axes, default stick fallback,
physical-sensor priority and fallback, forced sensor/stick/off modes,
motion handoff at the original frame boundary, hotplug/disconnect, and
ordinary non-MBC7 input. The graphics and guest hardware endpoints were
stubbed in that initial focused SDL/input test. The later integrated
validation also exercised the actual MBC7 register interface and reran
the full available hardware matrix; see
[latest integrated regression](#latest-integrated-regression).
The automated checks used virtual devices, not a physical V-Pad.

Previous Linux native-library tests used actual SDL3 offscreen rendering,
disk audio, a virtual PulseAudio sink and controlled Zenity subprocess
responses. These were integration observations, not proof of correct
behavior on every physical desktop, display server, or audio device.
Do not treat a headless smoke test as a replacement for visible file-picker
and normal audio-device testing.

## Test ROMs

The [Game Boy Test ROMs collection](https://github.com/c-sp/gameboy-test-roms)
provides a convenient collection of suites, expected screenshots and
instructions. Use a fixed release rather than a moving latest download when
comparing revisions. [v7.0](https://github.com/c-sp/gameboy-test-roms/releases/tag/v7.0)
provides the acid test ROMs and reference images used in this audit.
Several other audited ROM sets are older snapshots or source rebuilds;
see [Scope and configuration](#scope-and-configuration) for the actual
inputs rather than assuming byte identity with the collection.

**Exception: always build GBMicrotest from source.** The distributed ROMs
include stale binaries; use the rebuilt ROMs instead of mixing the two sets.

| Suite | Main coverage |
| --- | --- |
| [Blargg](https://github.com/retrio/gb-test-roms) | CPU instructions, instruction/memory timing, HALT, sound, OAM corruption |
| [Mooneye](https://github.com/Gekkio/mooneye-test-suite) | CPU, interrupts, timers, DMA, PPU, boot state, cartridge behavior |
| [Mooneye (wilbertpol)](https://github.com/wilbertpol/mooneye-gb) | Additional timing and hardware observations |
| [GBMicrotest](https://github.com/aappleby/GBMicrotest) | Small cycle-sensitive CPU, bus, timer, PPU and APU observations |
| [Gambatte](https://github.com/pokemon-speedrunning/gambatte-core) | DMG/CGB numeric results, multi-byte DMA/IRQ patterns, RGB reference frames and audio activity |
| [Mealybug Tearoom Tests](https://github.com/mattcurrie/mealybug-tearoom-tests) | PPU mode 3, mid-scanline writes, window/sprite/palette timing |
| [SameSuite](https://github.com/LIJI32/SameSuite) | APU and other fine-grained hardware behavior; check model eligibility |
| [AGE test ROMs](https://github.com/c-sp/age-test-roms) | Register accessibility, bus behavior, memory, timing and OAM |
| [dmg-acid2](https://github.com/mattcurrie/dmg-acid2) | DMG and CGB compatibility rendering, sprite priority, window and background |
| [cgb-acid2](https://github.com/mattcurrie/cgb-acid2) / [cgb-acid-hell](https://github.com/mattcurrie/cgb-acid-hell) | Native Color drawing, VRAM attributes, sprite priority and raster stress |
| [rtc3test](https://github.com/aaaaaa123456789/rtc3test) | MBC3 RTC registers, rollover, halt and sub-second timing |
| [MBC3 Tester](https://github.com/EricKirschenmann/MBC3-Tester-gb) | MBC3 cartridge functionality |

Check each suite's documentation for supported hardware, completion
conditions, output formats and toolchain requirements. A CGB-compatible
cartridge header or `.gbc` extension does not by itself make a test CGB-only.

### Building GBMicrotest

Install [WLA-DX](https://github.com/vhelin/wla-dx), with `wla-gb` and
`wlalink` on your PATH. The reference source revision is
[463eb6bc0fe31d61781ef63060ad6d74090c0255](https://github.com/aappleby/GBMicrotest/tree/463eb6bc0fe31d61781ef63060ad6d74090c0255),
built with WLA-DX 10.9
([a8880e7427b7ca5e58f1c780d9fce209dc8edc72](https://github.com/vhelin/wla-dx/tree/a8880e7427b7ca5e58f1c780d9fce209dc8edc72)).

In a Bash shell (e.g. Git Bash or WSL), clone the upstream GBMicrotest
repository to a separate directory. The following `tests/*.s` and `bin/`
paths refer to that external repository, not to the GoodBoy source tree:

```sh
git clone https://github.com/aappleby/GBMicrotest.git
cd GBMicrotest
git checkout 463eb6bc0fe31d61781ef63060ad6d74090c0255

# Keep rebuilt ROMs separate from the repository's precompiled bin/.
set -eu
mkdir -p built-dmg
for source in tests/*.s; do
    name=$(basename "$source" .s)
    wla-gb -Itests -DDMG -o "built-dmg/$name.o" "$source"
    printf '[objects]\n%s\n' "built-dmg/$name.o" > "built-dmg/$name.link"
    wlalink -S "built-dmg/$name.link" "built-dmg/$name.gb"
    rm "built-dmg/$name.o" "built-dmg/$name.link"
done
```

This revision contains 513 test sources. The rebuilt versions of
`line_153_lyc_a`, `line_153_lyc_b`, `line_153_lyc_c` and
`ppu_spritex_vs_scx` differ from those in the upstream `bin/` directory.
Rebuilding alone resolves the reported failures of the latter sprite test
and `line_153_lyc_b`. The other 509 ROMs are byte-identical.
Do not score older binaries as additional tests of the same source revision.

## Interpreting results

A test must reach its documented completion condition before being scored.
An arbitrary timeout, blank display, non-crashing execution or absence of
a failure message does not constitute a pass.

| Suite | Completion and result |
| --- | --- |
| Blargg | Use the suite-defined runtime and final serial, screen or cartridge-RAM result; verify the individual subtests. |
| Mooneye / SameSuite | Test-defined `LD B,B` (`0x40`) breakpoint; success registers B,C,D,E,H,L = 3,5,8,13,21,34. Some tests use screenshots or manual observations instead. |
| Mooneye (wilbertpol) | Test-defined `0xED` completion marker and the same Fibonacci register signature. Intercept the marker in the harness, not in the emulated CPU implementation. |
| GBMicrotest | Standard HRAM result: FF80 actual, FF81 expected, FF82 = 01 on success or FF on failure; exceptions use their documented visual or memory result. |
| Gambatte | Compare the expected numeric LCD pattern, audio activity, or reference image according to the test name. Use the specified emulated runtime (normally 15 LCD frames). |
| Mealybug / dmg-acid2 | Compare the complete 160x144 LCD output at the suite's documented endpoint with the proper model reference. |
| AGE | Fibonacci result at the test-defined `LD B,B` breakpoint, or model-specific screenshot for visual tests. |
| rtc3test | Select all three subtests and compare the reported results against their documented expectations/tolerances. |

For a breakpoint-based test, recognize the actual terminal marker, not every
ordinary occurrence of an instruction byte. For GBMicrotest, use FF82 as
the standard success flag; equality between FF80 and FF81 is not sufficient.
Record both values for investigation.

`ppu_spritex_vs_scx` is an exception: at the pinned source revision it
performs its own comparisons and reports via the terminal VRAM write loop.
The source-built ROM enters the success loop at `0x376B` or the failure
loop at `0x3772`. Confirm the terminal write (success value `0x55` at
VRAM `0x8000`) rather than waiting for an HRAM flag it does not write.
Use the generated symbols if the source or linker layout changes.

### PPU image comparisons

Compare raw DMG shade indices or normalized grayscale pixels, not the
user-facing green palette, scaled window, filtering or a debug overlay.
Use exactly 160x144 active pixels and a complete frame at the correct
completion point. Apply any suite-specific comparison rules consistently.

For Mealybug, prefer a genuine DMG-B reference wherever provided. Otherwise
use the available DMG reference provisionally and record its actual model.
In the pinned collection there are two explicit DMG-B references:

- `m3_lcdc_bg_en_change_dmg_b.png`
- `m3_lcdc_win_en_change_multiple_wx_dmg_b.png`

The other 22 references are labeled `dmg_blob`. Do not silently substitute
the blob references for the two B-specific images, or describe all 24 as
physical DMG-B captures. A common SoC package/board identifier by itself
does not establish the silicon revision.

For native CGB use the complete RGB555 framebuffer, not the legacy
shade/index buffer. Apply the reference suite's exact color conversion:
AGE and the acid tests expand each 5-bit channel with
`(v << 3) | (v >> 2)`. Gambatte's CGB image tests use its reference
matrix-based color conversion and mask off the low three bits per
channel. Do not compare RGB888 screenshots from differently configured
LCD color filters.

CGB compatibility mode emits both RGB555 colors and the existing
four-shade diagnostic buffer. Use the latter to test monochrome mixer
timing independently of the boot-selected palette. When normalizing
the AGE/dmg-acid2 references used here: white → 0, bright green or
pink → 1, blue or dark red → 2, black → 3. Use the complete RGB555
framebuffer (with the same RGB conversion as the reference) to verify
colorization itself. The 62 direct compatibility reference checks
described below use exact RGB, not shade normalization.

Mealybug CGB-C and CGB-D have model-labelled references; not every ROM
has an image for every model. A comparison against SameBoy is valuable
when a capture is absent but is not a hardware-oracle score. Retain the
number of pixels differing, the model and the available oracle, rather
than calling a visually similar output exact.

### Result classifications

Keep these cases distinct in the test report:

- **PASS**: the eligible test reaches completion and matches its oracle.
- **FAIL**: the completed test disagrees with its oracle.
- **TIMEOUT / CRASH**: the eligible test did not complete normally; investigate
  separately rather than hiding it.
- **MANUAL**: a test without a reliable automated oracle, or requiring input
  or independent visual/audio observations. Record the observation if done.
- **OUT OF SCOPE**: a different hardware model/revision or an unimplemented
  feature outside the tested target; record the reason explicitly.
- **KNOWN TEST DISCREPANCY**: a mismatch for which independent evidence
  challenges the test expectation. Preserve the original FAIL result and
  report the diagnostic separately until the upstream oracle is corrected.
- **COVERED**: an equivalent subtest verified through its combined ROM;
  do not count it as an additional independent pass.

## Known test discrepancies

These findings describe the pinned ROM versions, not permanent exclusions.
Recheck them when the relevant test source, hardware evidence or emulator
implementation changes.

| Test | Observation |
| --- | --- |
| GBMicrotest `halt_op_dupe_delay` | Expected DIV = `55`; GoodBoy and the DMG-B netlist both read `01`. The source resets DIV then reaches its first increment. Correcting the assertion to `01` passes; reducing 58 NOPs to 57 or removing the duplicate fetch gives `00`. |
| GBMicrotest `stat_write_glitch_l154_d` | Expected IF = `E0`; GoodBoy and the DMG-B netlist both read `E1`. The test crosses VBlank without clearing its request. LOPE (IF.0) is independent of LALU (IF.1); the STAT write does not clear LOPE. A diagnostic assertion of `E1` passes. |
| AGE `oam-write-dmgC` | The source declares testing on DMG-CPU C (blob), not B. A mismatch with this oracle is not evidence by itself of a DMG-B OAM bug. Retain the C result separately; seek a DMG-B-specific oracle. |
| Blargg `interrupt_time` | The standalone ROM's CGB-oriented expectation is not a DMG pass requirement. Keep model-specific results separate. |
| Blargg OAM bug `7-timing_effect` | Covered by the passing combined OAM bug ROM in the reference audit; record stand-alone execution separately if available. |
| Gambatte `scx_during_m3_spx2`, `scx_during_m3_spx2_ds`, `scx_attrib_during_m3_spx2_ds` | The eight differing pixels in each image are OBJ palette 0 color 2, which the ROMs do not initialize. All three original CGB boot ROMs leave the relevant bytes untouched in native mode. The unmodified ROMs match their references when the initial palette color is 0x4261; preserve the raw score. See [native CGB OBJ palette power-up](#native-cgb-obj-palette-power-up). |

The two GBMicrotest readbacks were reproduced by executing the unmodified
source-built ROMs in
[msinger/dmg-sim](https://github.com/msinger/dmg-sim/tree/786f8c8aaac7ae507eac2a59f2a7d3d5e91dfe66),
the reverse-engineered DMG-CPU B SystemVerilog model, using its default
propagation delays. The testbench used a minimal boot stub, accelerated
oscillator stabilization, simplified OAM/wave RAM and behavioral external
memory. These are gate-level observations, **not new measurements on a
physical console**. Diagnostic ROMs with changed expected values must not
be silently substituted for the original test suite.

## Latest integrated regression

See [the 1.3.0 release regression](#130-release-regression--29-december-2026)
for the current candidate audit. The following section retains the earlier
integrated RTC/mapper results as historical evidence.

**Historical integrated regression — 27 December 2026, shared RTC
persistence, rejection diagnostics and shutdown timestamp correction.** This includes the preceding HuC1/HuC3,
cartridge infrared, HuC3 MCU/alarm, MBC30/MBC7, SDL controller/motion and
configuration work. The final source built successfully in Linux Release
mode using GCC, C++20 and SDL 3.4.0. The final shutdown correction also
received a manual Windows verification with Pokémon Gold.

The reconstructed regression selection contains **27,383 ROM/model
configurations**. All were freshly executed on the final candidate and
matched the immediately preceding recorded endpoints.

| Operating mode | Configurations | Unchanged endpoints |
| --- | ---: | ---: |
| Physical DMG (0/A/B/C) | 3,675 | 3,675 |
| CGB monochrome compatibility | 2,184 | 2,184 |
| Native CGB (0/A/B/C/D/E) | 21,524 | 21,524 |
| **Total** | **27,383** | **27,383** |

The earlier input/mapper, HuC1/HuC3, alarm and ownership work used a
26,522-configuration selection (26,419 available ROM/model configurations
plus 103 supplemental source-built AGE configurations). All its endpoints
were retained. The final RTC replay uses a reconstructed selection with
different per-suite and per-model counts; it is not the sum of those two
matrices or a claim that additional hardware-reference tests now pass.

See [shared RTC validation](#shared-rtc-implementation-and-persistence)
for direct clock-ownership and file-format checks, and
[RTC shutdown checkpoint and frame pacing](#rtc-shutdown-checkpoint-and-frame-pacing)
for the separately exercised pacing, persistence and restart paths.

### Coverage by suite

| Test suite | Configurations | Unchanged endpoints |
| --- | ---: | ---: |
| Gambatte hardware tests | 23,058 | 23,058 |
| GBMicrotest (rebuilt from source) | 1,026 | 1,026 |
| Mooneye standard | 789 | 789 |
| Mooneye (wilbertpol) | 860 | 860 |
| SameSuite | 462 | 462 |
| Mealybug Tearoom | 274 | 274 |
| Blargg | 304 | 304 |
| AGE (collection v7) | 296 | 296 |
| AGE (additional source-built cases) | 139 | 139 |
| Scribbltests | 80 | 80 |
| Little Things GB | 20 | 20 |
| Turtle tests | 20 | 20 |
| MBC3 Tester | 10 | 10 |
| dmg-acid2 | 10 | 10 |
| RTC3test | 11 | 11 |
| Bully | 6 | 6 |
| cgb-acid-hell | 6 | 6 |
| Strikethrough | 6 | 6 |
| cgb-acid2 | 6 | 6 |
| **Total** | **27,383** | **27,383** |

Coverage by physical model (includes native and compatibility
configurations where applicable):

| Model | Configurations |
| --- | ---: |
| DMG-0 | 43 |
| DMG-A | 44 |
| DMG-B | 2,742 |
| DMG-C | 846 |
| CGB-0 | 3,951 |
| CGB-A | 3,951 |
| CGB-B | 3,951 |
| CGB-C | 3,953 |
| CGB-D | 3,951 |
| CGB-E | 3,951 |
| **Total** | **27,383** |

GBMicrotest uses the source rebuild rather than stale or defective
distributed binaries. The reconstructed selection exercises 513 files on
both DMG-B and DMG-C (512 unique binaries; the duplicate adds two
configurations). The earlier AGE rebuild used RGBDS 1.0.1: 28 of 50
rebuilt ROMs were byte-identical to collection v7 and 22 differed.
The current supplemental selection contains 139 ROM/model
configurations. Six native CGB acid-hell configurations are included.
The 36 earlier synthetic clock-domain cases are separate evidence and
are not added to this matrix.

### Interpretation

The headless harness ran the production guest core at fixed emulated
clock limits (or a recorded terminal PC where applicable), bypassing
real-time host delivery and loading clean guest state. Endpoint
fingerprints cover CPU/register and memory state, final/partial
framebuffer, native PCM and clock state. Known hardware-reference
mismatches and unscored/manual or incomplete tests are included as
stability checks; matching an endpoint does not convert it to a
hardware-reference pass. Not every configuration is eligible for the
same hardware oracle. Consequently the 27,383/27,383 result is a
**zero-new-regression result**, not a hardware-accuracy percentage.
The separately scored reference results below retain their original
denominators and revision-specific caveats. Earlier 25,106-, 26,522-
and 36,845-comparison matrices used different selections and are not
additive with this one.

The RTC lifecycle harness is a separate test: it runs the production
guest clock path and frame pacer with controlled host clocks, execution
cost and sleep behavior, and performs actual file save/reload operations.
The Linux desktop tests use real host clocks and SDL dummy audio/video.
Neither result alone proves hardware-reference accuracy, Windows host
timer behavior or live BGB interoperability.

### Focused mapper and input verification

| Check | Result |
| --- | --- |
| Original MBC3/MBC30 integration | 80/80 guest configurations; 342,734 direct checks |
| Original MBC7 integration | 22/22 guest configurations; 55,942 direct checks |
| SDL custom gamepad database | 79/79 assertions |
| Configurable motion axes | 125/125 assertions |
| Actual MBC7 register bridge | 178/178 assertions, including unchanged EEPROM contents |
| Virtual-controller stress, motion disabled/enabled | 20,000 frames per mode; 68,117 assertions and 2,604 logical joypad edges per mode |
| Earlier boolean cleanup: CPU F and APU NR52 | 4,096/4,096 exhaustive flag/status packing cases |
| Earlier boolean cleanup: MBC7 EEPROM | 28,534/28,534 direct checks across 22 physical-model/mode configurations |
| Earlier boolean cleanup: separate MBC7 latch diagnostics | 20/20 unchanged guest endpoints |
| HuC1 initial integration | 450,851 direct checks across 22 model/mode configurations; 20/20 guest configurations |
| Latest HuC3 banking, MCU and RTC | 450,453 direct checks across 22 configurations plus persistence and mirrors; 20/20 guest configurations |
| HuC3 alarms and cartridge speaker | 88,667 direct checks across 22 configurations plus repeats, deferred commands and offline alarms; 20/20 alarm guest configurations |
| Earlier shared RTC/legacy persistence/clock ownership | 347 direct checks |
| Final RTC progression, persistence and rejection diagnostics | 14,174 direct assertions |
| RTC shutdown/pacing and immediate restart | 53/53 paired lifecycle cases; 53/53 immediate reloads |
| RTC shutdown during injected peer waits | 8/8 unchanged save and clock endpoints |
| Actual Linux SDL RTC restart cycles | 48 clean exits across four configurations, interleaved before/after |
| MBC3 original RTC vs. extended RTC | 20,000 deterministic mixed operations; identical digest |

The three focused SDL harnesses also passed with AddressSanitizer and
UndefinedBehaviorSanitizer. The randomized virtual-controller stress
run exercised 40,000 frames and 136,234 assertions in total. The
22 EEPROM configurations comprise four DMG models at normal speed and
each CGB revision in compatibility mode, native normal speed and native
double speed. The 20 guest latch diagnostics exercise DMG-capable and
CGB-flagged headers on all ten model selections.

The optimized Linux desktop and headless executables, and all 19
instrumented object files, were byte-identical before and after the
boolean warning cleanup. The preceding portable input build was also
reported working under MSVC; actual MSVC diagnostics for the subsequent
cleanup were not independently checked. The headless replay does not
replace real SDL audio, frame-pacing, network-link or physical gamepad
tests. The original mapper and gameplay checks are described in
[integration tests](#integration-tests).

## Reference regression results

### Scope and configuration

The following raw hardware-reference results were rechecked on
26 December 2026 after
the CGB square-clock DIV-write, CH1 retrigger and NR10 sweep-overflow
corrections, following the earlier LCD, DMA, timer, post-boot and
compatibility-colorization work. The complete 36-table regression
matrix was rerun on freshly compiled production core sources. The
previous original-firmware and early-CGB WRAM DMA contention audits
remain separate evidence, not additional passes. This is a locally
audited source snapshot, not an asserted upstream commit.
The headless Release build uses GCC and C++20 with production CPU,
scheduler, memory, PPU, APU, DMA, serial and RTC modules. Headless
adapters capture output without an actual SDL window or audio device.
Instrumented and counterfactual builds are used only for diagnostics.
Earlier RTC page, serial/network and infrared integration checks are
recorded separately.

Inputs: the previously audited ROM snapshots and source rebuilds,
rather than an assumed byte-identical download of every suite from
Game Boy Test ROMs v7.0.

| Suite | Audited input |
| --- | --- |
| Blargg | Prior 58-ROM compiled snapshot; matches the corresponding v7.0 ROMs. |
| Mooneye | Compiled 2021-10-31 snapshot at [1ae00bf](https://github.com/Gekkio/mooneye-test-suite/tree/1ae00bf). |
| Mooneye (wilbertpol) | Selected ROMs in the previously audited wilbertpol snapshot; hashes verified against the preceding run. |
| SameSuite / AGE | Rebuilt from the previously audited upstream source archives with RGBDS 1.0.4. The archive SHA-256 identifiers are listed below. |
| GBMicrotest | Source revision and WLA-DX version specified in [Building GBMicrotest](#building-gbmicrotest). |
| Gambatte / Mealybug | Recovered hardware test ROMs and model reference images used consistently during development. Exact upstream commit for these local snapshots was not established here. |
| Acid tests | Game Boy Test ROMs v7.0 ROMs and reference images; the AGE supplemental image checks also used matching-named v7.0 reference images for the rebuilt AGE ROMs. |
| rtc3test | v0.4, rebuilt with RGBDS 1.0.4 using legacy assembler-syntax compatibility changes, not altered timing instructions. |

Source archive SHA-256 identities for the two rebuilt suites:

- SameSuite: `366f2447a62c113ecb58c862e9c869ce3d11fbe84b2682cc2e8e6cafe1cb8648`.
- AGE: `6958960f0129c8dcad828fb289f4769991f144ca60b75f3ff5cc168fbdf8b407`.

These identify audited inputs, not files included with GoodBoy. The
original test logic and expected values were not edited to obtain
passes. The DMG regression checked the existing ROM hashes. The
additional CGB scores below compare against the available reference
results, not just unchanged baseline classifications. A different
source version, assembler or capture may produce different results.

### DMG-CPU B

| Suite | Passes / scored | Other results and coverage |
| --- | ---: | --- |
| Blargg | 43/44 | One incomplete standalone OAM test; passing combined OAM ROM. The CGB-oriented interrupt-time expectation and CGB sound entries are not part of this DMG run. |
| Mooneye | 94/94 | Selected eligible DMG acceptance and mapper ROMs. |
| Mooneye (wilbertpol) | 95/95 | Separately rerun with the `0xED` completion marker, using longer emulated limits for the six sprite timing cases. |
| GBMicrotest, rebuilt | 481/483 | Two known original oracle mismatches; 30 manual cases excluded from the scored denominator. |
| Gambatte DMG hardware tests | 1873/1873 | 1651 numeric, 133 image, 89 audio. |
| Mealybug | 24/24 | Two hardware DMG-B and 22 DMG-blob shade references, no differing pixels. |
| SameSuite | 5/5 | Selected DMG-compatible ROMs. |
| AGE register | 10/11 | Cross-revision DMG-C OAM mismatch. |
| AGE image | 2/3 | Cross-revision DMG-C palette-write mismatch. |
| dmg-acid2 | 1/1 | 23,040/23,040 matching shade pixels. |
| rtc3test | 3/3 pages matched | Earlier OAM DMA revision: Basic, Range, Sub-second Writes; differential comparison against prior page hashes. |

The broad DMG regression consists of **2,567 ROM executions**: 1,873
Gambatte, 513 GBMicrotest, 94 Mooneye, 44 Blargg, 24 Mealybug, 14 AGE
and five SameSuite. Results are 2,532 passes, 30 manual entries, two
GBMicrotest oracle disagreements, one incomplete Blargg case and two
AGE reference mismatches. That full reference regression reproduces the
recorded verdicts, framebuffer and CPU/memory/timer state comparison
results and PCM comparison results. A separate direct paired run of
the combined experimental APU correction against the preceding
accepted build also matched the state/PCM signatures and framebuffers in all 2,567
cases. The earlier pre-CGB reference
comparisons retain the intentional post-boot state/analog differences
documented above. The 95 Wilbertpol tests and dmg-acid2 were rerun
separately. The three earlier RTC page checks are also additional
results rather than part of that count.

The original 481/483 GBMicrotest result is preserved even though the
two discrepancies were reproduced against dmg-sim. A separate earlier
diagnostic with corrected assertions passed 483/483; the 30 manual
cases remain unscored. For AGE the references are from DMG-C and cannot
on their own prove a revision-B defect. See
[Known test discrepancies](#known-test-discrepancies).

### CGB timing and rendering

#### Raw hardware-reference snapshot (26 December 2026)

The table reports the recorded raw results for each physical model
selection. The common Gambatte expectations are labelled CGB-04C
(CGB-C) or are shared oracles. Repeating them across all six models
is useful coverage, not an assertion that the reference applies
unchanged to every revision.

| Suite / reference | CGB-0 | CGB-A | CGB-B | CGB-C (default) | CGB-D | CGB-E |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Gambatte single-value numeric (raw CGB-04C) | 2,552/2,555 | 2,555/2,555 | 2,555/2,555 | 2,555/2,555 | 2,548/2,555 | 2,539/2,555 |
| Gambatte additional LCD-numeric (raw CGB-04C) | 451/465 | 455/465 | 455/465 | 465/465 | 465/465 | 439/465 |
| Gambatte combined numeric (raw CGB-04C) | 3,003/3,020 | 3,010/3,020 | 3,010/3,020 | 3,020/3,020 | 3,013/3,020 | 2,978/3,020 |
| OAM DMA LCD-numeric subset (raw CGB-04C) | 377/387 | 377/387 | 377/387 | 387/387 | 387/387 | 361/387 |
| Gambatte native RGB images (raw CGB-04C) | 195/198 | 195/198 | 195/198 | 195/198 | 170/198 | 170/198 |
| Mooneye (CGB-compatible selection) | 86/86 | 86/86 | 86/86 | 86/86 | 86/86 | 86/86 |
| AGE register (B/C/E oracles) | — | — | 27/27 | 27/27 | — | 27/27 |
| AGE caution speed-switch tests | — | — | 1/1 | 1/1 | — | 1/1 |
| AGE images (native RGB / normalized compatibility shades) | — | — | 7/7 | 7/7 | — | 7/7 |
| Mealybug (model-labelled shade references) | — | — | — | 27/27 | 20/20 | — |
| Mealybug vs. SameBoy 1.0.2 (shade comparison) | — | — | — | 21/31 | 21/31 | 21/31 |
| cgb-acid2 (exact RGB image) | Pass | Pass | Pass | Pass | Pass | Pass |
| cgb-acid-hell (shared RGB reference) | Pass | Pass | Pass | Pass | 22864/23040 px | Pass |
| dmg-acid2 (CGB compatibility, exact RGB) | Pass | Pass | Pass | Pass | Pass | Pass |

A dash means no model-labelled score was established. The AGE
caution ROMs are explicitly separated from the ordinary acceptance set.
The acid tests compare 23,040 pixels at a fixed 3,000,000-dot capture.
cgb-acid2 now passes on all six models (the historical 158-pixel
bottom-label displacement was resolved). Against the shared RGB
reference, cgb-acid-hell differs by 176 pixels on CGB-D only. The
earlier comparison with SameBoy 1.0.2 configured for each model
matched all 23,040 pixels for every revision. That is a per-model
emulator comparison, not a newly measured hardware reference.
The normalized compatibility-mode tests remain independent timing
checks. The additional exact-color validation now passes all 62
reference configurations (47 Mealybug, 9 AGE and 6 dmg-acid2).

**Gambatte numeric scoring:** the 2,555-case phase/timing selection
compares the value at the ROM's result code at PC 7000h, applying its
AND mask when required, with a 1,123,584-dot budget. The other 465
`cgb04c_outHEX...` cases use the upstream hexadecimal-glyph oracle in
the captured LCD output at the same budget. They include multi-byte
values and cases without a suitable single-value result breakpoint.
The two selections are disjoint. When scoring DMG-header LCD-numeric
tests in CGB compatibility mode, decode the shade-index output, not
the native-color pixel buffer. All 18 such model/test runs in the
supplemental selection were rechecked with the correct capture channel.

The earlier OAM DMA / auxiliary OAM, IRQ/HDMA and VRAM-write-aperture
work addressed 209, nine and one LCD-numeric disagreements per model,
respectively. Subsequent revision-specific investigations deliberately
retain departures from shared CGB-C expectations. The 387-case OAM
DMA row is a subset of the 465 LCD-numeric cases, not an additional
independent suite.

**Historical 26 December raw numeric result:** 15,304/15,330 single-value and
2,730/2,790 LCD-numeric cases, for **18,034/18,120** combined.
CGB-C is 3,020/3,020. The 86 raw mismatches are separated by model and
evidence in [Remaining CGB follow-up](#remaining-cgb-follow-up).
There is no blanket adjusted 100% score. A raw reference mismatch
measures disagreement with the supplied oracle, not necessarily
incorrect emulation. Separate original-firmware explanations,
revision-dependent behavior supported by matching-model comparisons or
hardware tests, and unresolved differences that require better
evidence. A demonstrated defect requires evidence of incorrect behavior
under the corresponding hardware model and test preconditions; forcing
a wrong-revision expectation is not a correction.

The common CGB-C images have three raw mismatches, each eight pixels
different: `scx_attrib_during_m3_spx2_ds`, `scx_during_m3_spx2` and
`scx_during_m3_spx2_ds`. The uninitialized OBJ palette explains these
cases (see below). CGB-D/E disagree with another 25 CGB-04C image
expectations each; model-labelled Mealybug captures and SameBoy support the held
SCY sample, while precise late-silicon apertures still require hardware
verification.

#### Native CGB OBJ palette power-up

The three SCX image ROMs initialize BG palettes but not OBJ palette
0, color 2 (bytes 4 and 5). All differ at X=0, Y=0–7 only. The
instrumented GoodBoy, Gambatte and SameBoy renderers agree on the
affected map column, tile data and sprite/pixel selection. The
relevant map capture at the SCX 0x60-to-0xC0 transition retains
address 0x981D; GoodBoy's OBJ mixer resolves palette 0, color 2 at
the leftmost sprite pixel. Gambatte's fixed initial palette dump
contains bytes 0x61 and 0xC2 (RGB555 0x4261). GoodBoy uses deterministic
zero for unwritten native OBJ palette RAM; SameBoy initializes the
palette with randomized data.

To verify whether boot firmware initializes those bytes, run the
original, separately supplied CGB-0 (`cgb0_boot.bin`), CGB
(`cgb_boot.bin`, on a CGB-C model) and CGB-E (`cgbE_boot.bin`)
boot ROMs in SameBoy 1.0.2, observing writes to FF68–FF6B until
the FF50 boot-ROM handoff. Seed both palette banks with two different
known patterns before boot; exercise a native CGB cartridge and two
DMG-compatible cartridge headers (one matching a boot palette entry,
one unrecognized).

| Boot ROM / model | Distinct BG bytes written | Distinct OBJ bytes written (native) | Distinct OBJ bytes written (compatibility) |
| --- | ---: | ---: | ---: |
| CGB-0 | 64/64 | 1/64 | 16/64 |
| CGB / CGB-C | 64/64 | 1/64 | 16/64 |
| CGB-E | 64/64 | 1/64 | 16/64 |

All 18 boot runs completed. In native mode each boot ROM writes
zero to OBJ byte 0 107 times, leaves bytes 1–63 unchanged, and
hands off with OBPI storage 0x81. In compatibility mode the boot
program initializes the first two OBJ palettes with the selected
colors (bytes 0–15); the remaining 48 bytes retain their initial
contents. This is a firmware-execution result in an emulator, not
a physical measurement of palette RAM power-up behavior.

As a second experiment, run the three original, **unmodified** SCX
test ROMs through each original boot ROM, with the following
initial OBJ palette 0 color 2 values. The observed 15-bit color
survives boot and is used by the guest.

| Initial RGB555 color | Post-boot and displayed color | Differences from reference per ROM | Runs (3 ROMs × 3 boot revisions) |
| --- | --- | ---: | ---: |
| 0x0000 | 0x0000 | 8 | 9 |
| 0x001F | 0x001F | 8 | 9 |
| 0x4261 | 0x4261 | 0 | 9 |

All 27 runs behaved as shown. In the independent guest-controlled
experiment, explicitly initializing the same palette entry before
LCD enable to 0x4261, 0x2D3F, 0x001F or 0x7FFF made the complete
RGB555 framebuffers of all three ROMs match across GoodBoy, Gambatte
and SameBoy (12 diagnostic variants). Logged GoodBoy raster events
were unaffected by the extra palette initialization apart from the
absolute starting epoch and resulting color. Only 0x4261 also
matches the original reference color.

The original Gambatte score remains **195/198** for CGB-0/A/B/C,
not 198/198. All three discrepancies are explained by unspecified
initial palette contents in the tested scenarios. This does not
establish a universal hardware power-up distribution, nor prove
perfect PPU emulation. No change was made to GoodBoy's timing or
palette initialization, and neither the boot ROMs nor diagnostic
ROMs are distributed with GoodBoy. There is no reason to copy a
fixed reference palette dump solely to pass these images.

#### Other CGB suite interpretations

**Mooneye:** the CGB selection exercises generic acceptance and
mapper tests, plus applicable CGB-labelled miscellaneous cases,
excluding GS/DMG/MGB/SGB-only and AGB-only cases. Use the original
ROM's header (the selected ROMs have DMG headers, so execute in CGB
compatibility mode), test-defined terminal address and Fibonacci
register/serial result. Extended the guest budget for initially
incomplete cases to 83,886,080 dots; all selected cases completed.
All six models score 86/86, including `misc/boot_div-cgb0` on CGB-0
and the selected boot HWIO and VBlank/STAT cases. In particular, do
not remove the CGB-0 firmware offset to match a CGB-C DIV oracle.

**AGE:** use only explicit model-suffix B/C/E references from the
available collection; the `ncm` cases exercise compatibility mode.
Use the terminal signature of the register tests after the result
screen is generated, and the complete final image for visual cases.
For B, C and E the final selections each pass 27/27 register ROMs,
1/1 separately declared speed-switch caution ROM and 7/7 images.
The model-labelled LCD, OAM and TIMA tests help distinguish real
revision behavior from raw shared-oracle mismatches.

**Mealybug:** native Color is not implied by selecting a CGB model
for a DMG-header ROM. The 31 ROMs compared per CGB-C/D/E use shade
normalization for compatibility rendering. Available model-labelled
captures score 27/27 for CGB-C and 20/20 for CGB-D; no CGB-E captures
were available in this set. Against SameBoy 1.0.2, 21/31 match on
each of C/D/E. A difference from an emulator is not a failure against
a physical capture, especially where GoodBoy matches the available
model-labelled image and SameBoy does not.

#### Additional IRQ/HDMA and VRAM timing verification

For normal-speed CGB IRQ/HDMA arbitration, an accepted interrupt
completes its entry before granting a later latched HDMA request;
HDMA already granted before interrupt acceptance retains precedence.
The 20 four-digit IRQ tests read back the IRQ return address or the
original stack value through HDMA, rather than only testing whether
an interrupt occurred. The established double-speed and DMG paths
were retained.

For the VRAM write boundary, a CPU write overlapping the raw Mode 3
ownership transition can still commit up to two dots after that
transition (dot 82 on an ordinary normal-speed CGB line, dot 80 on
the shortened startup line). The VRAM read, OAM write, STAT, DMA and
double-speed paths are unchanged. Of the 62 VRAM/LCD-bus test ROMs,
Gambatte passes 62/62 and SameBoy 1.0.2 passes 60/62; the latter
disagrees on both `prewrite_lcdoffset2_1_cgb04c_out1.gbc` and
`preread_lcdoffset2_1_cgb04c_out0.gbc`.

A separate CGB-C diagnostic sweep varies zero through eight speed
switches and the write-instruction delay (71 probes), with 11 further
LCD-startup timing probes. Agreement with Gambatte improves from
69/71 to 71/71 in the first sweep, including writes at dot 81 and 82,
and remains 11/11 in the startup sweep. These 82 generated probes
are differential checks, not independent hardware measurements, and
are not added to the 3,020-case per-model numeric denominator.

### CGB audio

| Test selection | CGB-0 | CGB-A | CGB-B | CGB-C (default) | CGB-D | CGB-E |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Gambatte audio activity (raw CGB-04C) | 86/95 | 95/95 | 95/95 | 95/95 | 74/95 | 74/95 |
| Gambatte speed-switch audio subset (overlaps above) | 36/36 | 36/36 | 36/36 | 36/36 | 18/36 | 18/36 |
| Blargg CGB sound singles | 11/12 | 11/12 | 11/12 | 12/12 | 12/12 | 12/12 |
| SameSuite APU (current v7, raw 70-ROM comparison) | 43/70 | 63/70 | 43/70 | 39/70 | 63/70 | 63/70 |
| SameSuite APU (current v7, explicit revision suffix filter) | 43/67 | 59/63 | 43/67 | 39/63 | 63/63 | 63/63 |
| SameSuite APU (unmodified RGBDS 1.0.4, suffix filter) | 40/67 | 53/63 | 40/67 | 39/63 | 57/63 | 57/63 |

For the Gambatte audio activity tests, compare whether audio is
changing or constant during the final emulated frame, not whether an
actual host audio device happens to be audible. The results here used
the core PCM range against the encoded audio0/audio1 expectation at
2,808,960 dots; the speed-switch subset is not added again. Blargg
CGB sound uses 12 individual ROMs and the completion signature in
cartridge RAM; the combined ROM is not counted. The early models'
remaining failure is `03-trigger.gb`. A separate counterfactual
disabled early-CGB extra length clocking on CGB-0/A/B: this made
Blargg's trigger test pass, but reduced the explicitly model-labelled
SameSuite CH1/CH2/CH4 length checks from 24/24 to 12/24 measured
samples each, and broke the matching CH3 length test. Retain the
early-length behavior and the raw Blargg score; do not make an
incompatible change to satisfy a shared expectation.

SameSuite's 70-ROM APU set is a raw comparison. The model-filtered
row excludes explicitly wrong revision suffixes (such as
`-cgb0B`, `-cgb0BC` or `-cgbDE`); the remaining generic tests may
still have expectations for a particular model. The pinned upstream
README documents that early CGB PCM readout glitches cause many
generic pulse/noise tests to fail on physical CGB-C and earlier,
and that NRx2 glitches differ between models. Consequently, even
the suffix-filtered denominator is **not** a model-specific
hardware-accuracy percentage. Keep original outcomes, trace
revision differences and compare with physical hardware where
possible. In the current run CGB-D/E pass every one of the 63
suffix-eligible ROMs; their seven raw failures on each model belong
to explicitly different revision suffixes. The early-model generic
test differences are not automatically explained by the suffix filter.

#### CH1 duty timing regression coverage

The alternate cold-start aperture acquires a pending duty edge before
the frequency reload, independently of whether frequency bit 10 falls.
The existing speed-domain and revision-specific reload paths are kept
separate. NR11 changes the duty decoder input; the PWM latch retains
its previous sample until an actual duty edge. An NR12 volume write
does not by itself re-sample the duty decoder. This applies to the
implemented CGB path without changing the DMG scheduler or APU.

The three previously investigated CH1 duty cases
(`ch1_duty0_pos6_to_pos7_timing_ds_6` and the two
`ch1_duty0_to_duty3_pos3` variants) pass their recorded CGB-04C
hardware expectations in both GoodBoy CGB-C and Gambatte. The
12-ROM neighboring duty family also agrees with Gambatte; 11 of those
ROMs carry an explicit CGB-04C expectation and all 11 pass. Differences
against another emulator alone are not remaining GoodBoy defects.
Gambatte and GoodBoy CGB-C each pass the complete 95-ROM audio set.

The pending-edge condition was generalized after a diagnostic sweep
varied the initial frequency, the destination frequency bank and the
double-speed trigger timing. Removing the incoming bit-10 restriction
improved agreement with Gambatte from 273/294 to **294/294** without
changing the existing audio results. The 210 additional diagnostic
configurations on the other five CGB revisions were also re-executed
against the experimental results. These generated tests are
differential regressions, not new physical hardware captures.

The earlier CH1 duty correction retained all 1,278 recorded Gambatte audio,
speed-switch, SameSuite and Blargg CGB sound results across six models.
For the 786 Gambatte audio and speed-switch configurations, a separate
paired execution also matched every recorded state field, PCM hash and
partial-sample signature against the pre-correction build. That earlier
full 28-table regression matched **31,300/31,300** configurations; the
3,430 supplemental configurations and 95 Wilbertpol DMG cases matched
as well. All 2,567 general DMG comparisons retained their verdicts,
framebuffer hashes and state/PCM signatures.

The raw cross-revision audio scores remain visible above. CGB-C has
95/95 Gambatte audio cases; CGB-A/B also match all 95. CGB-0 has nine
disagreements against the CGB-04C audio-activity oracle (two CH1
initial sweep-counter cases, five CH2 initial/reset envelope-counter
cases, and two CH2 initial length-counter cases). All nine reproduce
GoodBoy's result when both reference cores execute the original
CGB-0 firmware. The four additional CGB-0 LCD-numeric APU differences
are also reproduced. They are explained firmware-precondition
differences rather than demonstrated CGB-0 APU failures; see
[CGB-0 initial APU timing and original firmware](#cgb-0-initial-apu-timing-and-original-firmware).
CGB-D/E have 21 identical CH1 audio-activity discrepancies each,
involving duty pattern, pending duty transitions and initial channel
position. The 18/36 speed-switch activity score on D/E is an overlapping
subset, not 18 additional failures. Remaining hardware-revision
waveform/PCM differences need matching silicon evidence; these scores
are not physical accuracy percentages. No expectation was changed to
obtain a pass.

#### DIV-write square timing and NR10 sweep overflow

Historical timing-correction regression (superseded by the current v7
results in the next subsection). The six generic failures previously seen on both CGB-D and CGB-E
were first corrected by modeling ordinary DIV-write clock deferral
and retained normal-speed CH1 retrigger alignment on D/E, with the
existing late CGB sweep aperture. The subsequent historical shared
correction applied these events to every CGB revision without merging
their distinct PCM and envelope behavior:

- An ordinary DIV register write during active square-channel
  clocking materializes the pending APU quiet interval, invalidates
  the relevant quiet certificate and defers the active CH1/CH2
  terminal counters by two APU dots. This is separate from the
  speed-switch divider reset and requires no added per-dot polling.
- On a normal-speed CH1 retrigger, an unchanged acquired frequency
  period retains the two-dot alignment when the live counter is at
  the corresponding modulo-four phase. The existing double-speed
  reload and frequency-bank paths remain in place.
- During the NR10 write overflow aperture, the CGB adder uses the
  previous negate input rather than the DMG precharge-high carry.
  An already settled positive sum of 0x7FF does not overflow merely
  because another positive write occurs. The shifter transitions and
  the DMG precharge path are retained.
- The PCM rise mask remains enabled on CGB-0/B/C, not A/D/E.
  The early CGB envelope-write path and distinct D/E envelope-write
  path remain intact. These are separate from the shared clock event.

The following progression uses the unchanged 70-ROM set on every
model. The first column is the preceding fully documented
post-contention snapshot; the intermediate column is the accepted
D/E-specific correction; the last column is the current shared
correction.

| Model | Earlier snapshot | D/E correction | Historical shared correction |
| --- | ---: | ---: | ---: |
| CGB-0 | 43/70 | 43/70 | 46/70 |
| CGB-A | 57/70 | 57/70 | 63/70 |
| CGB-B | 43/70 | 43/70 | 46/70 |
| CGB-C | 39/70 | 39/70 | 42/70 |
| CGB-D | 57/70 | 63/70 | 63/70 |
| CGB-E | 57/70 | 63/70 | 63/70 |
| **Total raw** | **296/420** | **308/420** | **323/420** |

The six formerly failing generic cases are
`channel_1_stop_div`, `channel_2_stop_div`, `channel_1_sweep`,
`channel_1_sweep_restart`, `channel_1_volume_div` and
`channel_2_volume_div`. All six pass on CGB-A/D/E, while CGB-0/B/C
retain the PCM-mask-dependent single-byte sweep-restart difference.
The final correction yields 15 additional passes and 274 additional
matching readback bytes over the immediate accepted build
(24,609 to 24,883 of 29,034 bytes), with no test losing a pass.
All 420 official-build readback/verdict comparisons reproduce the
combined experimental results.

A targeted counterfactual removed the PCM rise mask on CGB-0/B/C:

| Per applicable model | Correct revision mask | Mask removed |
| --- | ---: | ---: |
| `channel_1_sweep_restart` | 143/144 | 144/144 |
| `channel_1_freq_change_timing-cgb0BC` | 16/16 | 14/16 |

Removing the mask would trade a specifically revision-labelled pass
for a generic sweep test pass. The original expectations and raw
failures are retained. Across the six targeted cases, each of
0/B/C matches 495/496 bytes; A/D/E match all 496/496 bytes on
each model.

The comparison against the audited Gambatte build, using the same
CGB-C test selection, gives 34/70 raw SameSuite passes. It fails all
six targeted ROMs (377/496 combined readback bytes), so its generic
test outcomes are not a sufficient oracle for these corrections.
In the separate 288-case CGB-C sweep probe, the changed overflow
aperture improves exact agreement with Gambatte from 252/288 to
273/288 but reduces agreement with SameBoy from 288/288 to 267/288.
The 72-case sweep probe on each of 0/A/B matches SameBoy in 69/72
rather than the former 72/72. Other square-phase probes also retain
disagreements, including eight new differences against SameBoy on
each of 0/B/C. These are emulator comparisons, not physical hardware
measurements. The new timing model is constrained by the test ROMs
and retains the tested revision-specific paths; the exact circuitry
remains a target for silicon measurements.

The last correction's full numeric, image, audio and DMG regression
was re-executed without new failures (see
[regression comparison and interpretation](#regression-comparison-and-interpretation)).
All 786 paired PCM/state comparisons are exact. A preceding
game/demo experiment also matched the accepted build in all 14
paired CGB-A/C workload runs (including compatibility mode), but
these particular executions performed no ordinary DIV writes.
They are an additional differential smoke check, not validation of
every write-sensitive game or an additional formal suite score.

#### Early-CGB square/DIV phase and SameSuite interpretation (27 December 2026)

Re-auditing the runtime-fixed source (commit
`f6ca4507746001c5ff5c35657c3d342175c376e6`) against the supplied
v7 binaries isolates a remaining error in the earlier DIV-write
deferral described above. Ordinary DIV writes must not arbitrarily
add two APU dots to the running CH1/CH2 terminal counters on CGB-0
through C. The correction removes that extra callback, leaving the
timer reset, DIV12 edge notification, frame-sequencer sampling,
serial reset, speed-switch reset and square trigger/reload paths
intact. The D/E path already bypassed this callback. No PCM-mask,
envelope-write or duty-bank selector changes are made.

The following independently decoded results use the unchanged ROM
result arrays and the model suffixes in each test filename. The
explicit-LDH RGBDS 1.0.4 rebuild retains the v7 instruction timing
and has the same result arrays; all 420 raw executions are included
for each version, but only applicable tests count here.

| Model | Eligible v7 before | Eligible v7 after | Unmodified RGBDS 1.0.4 before | Unmodified RGBDS 1.0.4 after |
| --- | ---: | ---: | ---: | ---: |
| CGB-0 | 41/67 | 43/67 | 43/67 | 40/67 |
| CGB-A | 53/63 | 59/63 | 59/63 | 53/63 |
| CGB-B | 41/67 | 43/67 | 43/67 | 40/67 |
| CGB-C | 37/63 | 39/63 | 42/63 | 39/63 |
| CGB-D | 63/63 | 63/63 | 57/63 | 57/63 |
| CGB-E | 63/63 | 63/63 | 57/63 | 57/63 |
| **Total** | **298/386** | **310/386** | **301/386** | **286/386** |

Both the original v7 and the explicit-LDH timing-compatible build
gain 12 applicable passes, with no lost pass, and gain 90 correctly
matched result bytes. All 140 D/E executions per version preserve
the exact WRAM result arrays, terminal outcomes and PCM/state
fingerprints, including the out-of-model labelled cases.

The unmodified source build is deliberately reported separately:
RGBDS 1.0.4 encodes the implicit high-memory DIV stores as EA 04 FF
(16 CPU T-cycles) rather than E0 04 (12 T-cycles) in the six affected
ROMs. For example, the source-built CH1 volume/DIV test contains
64 absolute DIV stores instead of the corresponding high-memory
stores. The unchanged expected samples measure oscillator phase
at the original instruction timing. The 15 lost applicable passes
in this unmodified build are real raw outcomes, not regressions
against the v7 timing oracle. Do not silently substitute adjusted
expected arrays or conflate these two builds.

| Test | Models | Matching bytes before -> after |
| --- | --- | --- |
| `channel_1_volume_div` | 0/A/B/C | 60 -> 64 / 64 |
| `channel_2_volume_div` | 0/A/B/C | 30 -> 32 / 32 |
| `channel_1_stop_div`, `channel_2_stop_div` | A | 53 -> 56 / 56 each |
| `channel_1_sweep` | A | 122 -> 144 / 144 |
| `channel_1_sweep_restart` | A | 142 -> 144 / 144 |
| `channel_1_sweep` | 0/B/C | 122 -> 133 / 144 |
| `channel_1_sweep_restart` | 0/B/C | 141 -> 142 / 144 |

SameBoy reproduces both volume/DIV readback arrays exactly on
0/A/B/C. Using the original standard CGB boot ROM, the generic
Gambatte CGB core matches all 64 CH1 volume/DIV samples and 30/32
CH2 samples; its two CH2 disagreements differ from the old
GoodBoy disagreements. Gambatte's DIV-reset path also rebases its
duty-event counter without moving the next event relative to the
current clock (PSG::divReset / DutyUnit::resetCc). The new CH1
sweep readbacks on 0/B/C match SameBoy byte-for-byte, and their
agreement with generic Gambatte improves from 115/144 to 126/144.
The A stop/DIV tests instead favor the ROM oracle over SameBoy;
Gambatte is closer to the corrected results for both. These are
independent emulator reproductions, not fresh hardware captures.
A one-dot counter increment produces the same samples in these
tests as deleting the artificial deferral, so the exact sub-dot
physical mechanism is not established by these ROMs alone.

The remaining 76 applicable early-model failures are all CH1/CH2
cases; the same-model SameBoy core fails all 76 and reproduces
60 result arrays byte-for-byte. The SameSuite APU README explicitly
warns that PCM reads on C and earlier can glitch in the M-cycle
of a change and that NRx2 zombie-mode behavior differs by revision
(only E was tested for the latter). Counterfactuals confirm this
is not a reason to disable the early readout behavior:

- Removing the PCM rise mask gains 48 generic passes, but loses
  the explicitly 0/B/C-labelled `channel_1_freq_change_timing-cgb0BC`
  on all three applicable models (16/16 -> 14/16).
- Forcing the late envelope-write path gains 13 generic passes,
  including the revision-sensitive NRx2 tests, without establishing
  that the late envelope values are correct on earlier silicon.
- Combining these changes gains 64 generic passes but still loses
  the three labelled passes. Removing the early STOP-write
  protection changes none of the 840 readback comparisons.

These diagnostics were run independently of the DIV correction.
Do not score these speculative settings as accuracy improvements.
Keep the physical revision selectors and the raw failures pending
additional revision-labelled hardware results, especially the
remaining sweep/STOP differences. The 875 Gambatte audio tests
have exact paired terminal results and PCM/state fingerprints
across the original selected DMG and CGB revisions. The patched
source binary independently reproduces all 840 v7/explicit-LDH
readbacks and all 1,295 source-build/audio outcomes from the
no-deferral experiment. The 12 non-APU SameSuite DMA, interrupt
and PPU results also retain their exact prior fingerprints. The
no-deferral experiment replays 6,945 Gambatte numeric, 1,321
Gambatte image, 1,289 other extended core and image, and 136
small-suite comparisons (9,691 total). Every prior terminal
result, oracle status and PCM/state fingerprint is identical.
The experiment uses the runtime-fixed headless production clock
dispatcher and established boot-state projections; the reference
emulators use the supplied boot ROMs. These comparisons do not
constitute direct hardware waveform measurements.

### Remaining CGB follow-up

The raw numeric matrix has 86 disagreements against the common
references. Many now have evidence of a firmware or hardware-model
difference rather than an identified emulator defect. The following
table reconciles every numeric mismatch, without double counting
the OAM DMA subset.

| Disagreement group | CGB-0 | CGB-A | CGB-B | CGB-C | CGB-D | CGB-E | Total |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Boot DIV / TIMA (single-value; firmware explained) | 3 | 0 | 0 | 0 | 0 | 0 | 3 |
| LCD startup and LY/STAT (single-value) | 0 | 0 | 0 | 0 | 5 | 6 | 11 |
| OAM read aperture (single-value) | 0 | 0 | 0 | 0 | 2 | 2 | 4 |
| Speed-switch TIMA (single-value) | 0 | 0 | 0 | 0 | 0 | 8 | 8 |
| Early WRAM/OAM DMA contention (LCD-numeric; revision-dependent) | 10 | 10 | 10 | 0 | 0 | 0 | 30 |
| Auxiliary OAM/DMA (LCD-numeric) | 0 | 0 | 0 | 0 | 0 | 26 | 26 |
| Initial APU timing (LCD-numeric; firmware explained) | 4 | 0 | 0 | 0 | 0 | 0 | 4 |
| **Total** | **17** | **10** | **10** | **0** | **7** | **42** | **86** |

The same 86 raw mismatches can be classified by their strongest
available explanation, without changing any raw pass count:

| Evidence / interpretation | Numeric comparisons |
| --- | ---: |
| Original CGB-0 firmware explains different DIV/TIMA and initial APU timing | 7 |
| Early WRAM DMA contention: same-model emulator reproductions, hardware A/B distinction | 30 |
| CGB-E auxiliary OAM decoder: same-model emulator reproductions | 26 |
| Late-model OAM read aperture: same-model emulator reproductions | 4 |
| Late-model LCD/STAT and speed-switch TIMA: constrained by model-labelled tests and counterfactuals | 19 |
| **Total raw disagreements classified** | **86** |

None of these groups is established as an emulation failure merely
by comparison with the shared CGB-C oracle. Matching-model emulator
agreement, especially where models share research, is not independent
physical proof. The exact remaining silicon behavior still needs
verification where described below, and unidentified defects may
remain. Image, audio and other suite outcomes are separate from this
numeric breakdown; in particular, the nine additional CGB-0 audio
differences are not included in the 86. Do not convert classified
differences to raw passes.

#### CGB-0 boot DIV and TIMA

Earlier post-boot diagnostics corrected the title/licensee palette
selection timing, native/compatibility handoff, CPU register state
and absolute raster phase. The original `whichboot.gb` v1.1 on
the CGB-C configuration reported GBC for its heuristic, exact CPU
register and timing matches after these corrections, with
AF=1180, BC=0000, DE=FF56, HL=000D and SP=FFFE. The reported timing
fingerprint was LY=90, DIV=1E.28. This is a prior diagnostic, not a
new result from the final headless matrix. The title/licensee
branches affect the boot handoff rather than the rate of the
running divider or LCD.

The three ROMs below do not reset DIV before measuring it. GoodBoy's
CGB-C native starting divider for their header is 0x1E9E; the CGB-0
firmware takes 524 additional T-cycles, so GoodBoy starts at 0x20AA.
The title/licensee-dependent boot projection is retained; this is
not an unconditional initial DIV value for all cartridges.

| ROM (CGB-04C expectation) | Raw expected | GoodBoy CGB-0 | Gambatte with CGB-0 boot | SameBoy with CGB-0 boot |
| --- | ---: | ---: | ---: | ---: |
| `div/start_inc_1_cgb04c_out1E.gbc` | 1E | 21 | 21 | 21 |
| `div/start_inc_2_cgb04c_out1F.gbc` | 1F | 21 | 21 | 21 |
| `tima/tc00_start_2_cgb04c_outF1.gbc` | F1 | F0 | F0 | F0 |

Both references executed a separately supplied original CGB-0 boot
ROM, not a skip-boot approximation. Gambatte without firmware
reproduces the published 1E/1F/F1 results. Running the CGB-0 boot ROM
in SameBoy's CGB-C model also reproduces 21/21/F0, isolating the
firmware timing effect. The TIMA ROM selects divider bit 9: on
CGB-C the falling edge at 0x2000 occurs before the read; on CGB-0
the next falling edge is 0x2400, after that read. In GoodBoy the
CGB-C increment occurs at T=354 and the read at T=356. Internal
counter snapshots of the three cores are taken at different
sub-cycle sampling points; compare the externally observable
transition rather than assuming raw counter snapshots are identical.

Eight generated ROM variants shifted the relevant read by complete
NOPs (4T), with the original cartridge header and code structure
otherwise retained. The results match across all three cores with
the CGB-0 firmware represented:

| Read | NOP counts | GoodBoy, Gambatte and SameBoy |
| --- | --- | --- |
| DIV | 9, 10, 11, 12 | 20, 20, 21, 21 |
| TIMA | 163, 164, 165, 166 | F0, F0, F1, F1 |

In a separate counterfactual build, removing the 524T correction
made all three shared CGB-C expectations pass on CGB-0, but
`misc/boot_div-cgb0` failed (the terminal BC/DE/HL signature was
4841/06FC/FF40 instead of 0305/080D/1522). The unmodified build
passes that Mooneye test. Retain the correction and the original
2552/2555 raw single-value score. This is strong independent
firmware-execution evidence, not a new physical-board trace.

#### CGB-0 initial APU timing and original firmware

Thirteen originally reported CGB-0 APU discrepancies are reproduced
by the original CGB-0 launch firmware: four LCD-numeric cases and
nine audio-activity cases. They depend on the initial divider/APU
sequencer phase. The relevant tests retain or observe the boot
handoff's timing rather than establishing identical CGB-C startup
conditions on every hardware revision.

To isolate the firmware variable, run the original, unmodified test
ROMs in Gambatte's CGB core, first with the supplied original CGB-0
firmware and then with the supplied original standard CGB firmware.
The runtime core and cartridge stay unchanged. Independently run
the original firmware in SameBoy 1.0.2 with the corresponding
CGB-0 or CGB-C model. Compare with GoodBoy's existing model-specific
skip-boot state. No modified boot ROM, test-specific initialization,
or changes to the cartridge instructions or reference expectations
are used. Boot sound and animation are excluded from guest capture:
the LCD result is sampled after approximately 16 guest frames, and
audio activity is measured over the final frame of a 40-frame guest
run (approximately 2,808,960 T-cycles after entry). The audio
comparison is activity versus silence, not bit-identical PCM across
emulators using different mixing and resampling implementations.

**LCD-numeric tests:** names are shortened below by omitting the
reference suffix and extension.

| Gambatte test | CGB-04C expected | GoodBoy CGB-0 | Gambatte original CGB-0 boot | SameBoy original CGB-0 boot |
| --- | ---: | ---: | ---: | ---: |
| `ch1_init_reset_sweep_counter_timing_nr52_3` | 1 | 0 | 0 | 0 |
| `ch2_init_reset_length_counter_timing_nr52_1` | 0 | 2 | 2 | 2 |
| `ch2_init_reset_length_counter_timing_nr52_2` | 0 | 2 | 2 | 2 |
| `ch2_init_reset_length_counter_timing_nr52_4` | 0 | 2 | 2 | 2 |

All four also reproduce the published CGB-C result in GoodBoy,
Gambatte and SameBoy with the standard firmware represented.

**Audio-activity tests:** 0 = silence, 1 = activity.

| Gambatte test | CGB-04C expected | GoodBoy CGB-0 | Gambatte original CGB-0 boot | SameBoy original CGB-0 boot | Gambatte original standard CGB boot | SameBoy original standard CGB boot |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| `ch1_init_reset_sweep_counter_timing_10` | 1 | 0 | 0 | 0 | 1 | 0 |
| `ch1_init_reset_sweep_counter_timing_9` | 0 | 1 | 1 | 1 | 0 | 0 |
| `ch2_init_env_counter_timing_3` | 0 | 1 | 1 | 1 | 0 | 0 |
| `ch2_init_reset_env_counter_timing_14` | 1 | 0 | 0 | 0 | 1 | 1 |
| `ch2_init_reset_env_counter_timing_15` | 0 | 1 | 1 | 1 | 0 | 1 |
| `ch2_init_reset_env_counter_timing_4` | 1 | 0 | 0 | 0 | 1 | 1 |
| `ch2_init_reset_env_counter_timing_7` | 0 | 1 | 1 | 1 | 0 | 1 |
| `ch2_init_reset_length_counter_timing_6` | 0 | 1 | 1 | 1 | 0 | 0 |
| `ch2_init_reset_length_counter_timing_7` | 1 | 0 | 0 | 0 | 1 | 1 |


Both reference emulators reproduce all nine GoodBoy CGB-0 audio
outcomes. In the unchanged Gambatte core changing only from original
CGB-0 to original standard firmware restores all nine published
CGB-04C expectations. SameBoy CGB-C with original standard firmware
matches six of the nine standard expectations; its three differing
CGB-C outcomes are included above rather than treated as independent
confirmation of the CGB-C oracle. GoodBoy CGB-C matches all nine and
the complete 95-ROM audio set.

| CGB-0 reference-difference group | Reproduced by original firmware in both reference cores |
| --- | ---: |
| DIV/TIMA numeric cases (earlier audit) | 3/3 |
| Initial CH1 sweep and CH2 length LCD-numeric cases | 4/4 |
| Initial CH1 sweep audio activity | 2/2 |
| Initial CH2 envelope audio activity | 5/5 |
| Initial CH2 length audio activity | 2/2 |
| **Total firmware-explained divergent comparisons** | **16/16** |

The 524T firmware-dependent divider offset established in the
DIV/TIMA investigation is retained by GoodBoy and changes the
initial APU sequencer timing relevant to these tests. The controlled
Gambatte experiment demonstrates that the original boot firmware
alone is sufficient to cause all thirteen APU outcomes; a different
runtime APU implementation is not required to explain them.

GoodBoy skips the animation by reconstructing the authentic
model- and cartridge-dependent post-boot state, including the
divider and APU sequencer. An HLE initializer, generic skip-boot
state, or replacement boot ROM can instead establish different
startup preconditions; making a CGB-0 configuration conform to
the CGB-04C test preconditions is not a correction of the emulated
hardware. These are not demonstrated CGB-0 failures, although
physical CGB-0 measurements remain valuable. Retain the raw
CGB-C-oracle scores for reproducibility: 86/95 audio (all nine
differences explained) and 3,003/3,020 numeric (seven firmware
differences explained, ten revision-dependent OAM DMA differences
corroborated below).
The 13 successful firmware-replay comparisons are additional
evidence, not a change to the original raw pass counts or a
proof of physical CGB-0 accuracy. No production code change is
needed for this finding.

#### CGB-0/A/B WRAM DMA contention and CGB-E auxiliary OAM

The ten early-model LCD-numeric mismatches per model involve a CPU
stack write during WRAM-sourced OAM DMA. The requested WRAM address
remains blocked while the CPU write can influence the current DMA
destination byte. The existing model resolves the write differently
according to physical CGB revision:

| Hardware model | OAM byte with competing WRAM write | Example: DMA 65, CPU 55 |
| --- | --- | --- |
| CGB-0/A | CPU write data wins | 55 |
| CGB-B | Low-dominant bitwise AND of DMA and CPU data | 45 |
| CGB-C/D/E | DMA data retained | 65 |

**Original ROM results.** Re-execute the ten affected, unmodified
CGB-04C-labelled ROMs in GoodBoy CGB-0/A/B/C, and in SameBoy 1.0.2
with the corresponding model and original supplied boot firmware
(CGB-0 launch firmware or standard CGB firmware). In Gambatte use
both original firmware versions with its unchanged CGB runtime core.
Decode the upstream hexadecimal glyphs from the captured LCD output.
All 30 early-model values reproduce exactly in SameBoy, as do the
ten CGB-C controls. Both Gambatte firmware choices match the CGB-C
oracle on all ten ROMs. Unlike the preceding initial-APU investigation,
changing the firmware alone is not sufficient to reproduce the early
DMA results in Gambatte; the contention rule differs at runtime.

The table abbreviates the original ROM names to their source page
and stack-pointer fields. All GoodBoy values shown match
SameBoy in the corresponding model. The CGB-C column also equals both
Gambatte boot-firmware results and the published CGB-04C oracle.
All byte values and addresses in these tables are hexadecimal.

| Source page | Stack pointer / variant | CGB-C oracle | CGB-0/A | CGB-B |
| --- | --- | --- | --- | --- |
| DF00 | C001 | 6576AA34 | 5576AA34 | 4576AA34 |
| C000 | C001 | 6576AA34 | 5576AA34 | 4576AA34 |
| DF00 | F001 | 65761234 | 55AA1234 | 45221234 |
| C000 | E001 | 65761234 | 55AA1234 | 45221234 |
| C000 | F001 | 65761234 | 55AA1234 | 45221234 |
| DF00 | C001 (2) | 6576FF34 | 5576FF34 | 4576FF34 |
| DF00 | FE01 | 65761298 | 65AA1298 | 65221298 |
| C000 | FE01 | 65761298 | 65AA1298 | 65221298 |
| DF00 | E001 | 65761234 | 55AA1234 | 45221234 |
| C000 | C001 (2) | 6576FF34 | 5576FF34 | 4576FF34 |

**Phase verification.** The 90 generated configurations vary fixed,
banked and echo WRAM write addresses, normal and double speed, and
the number of machine cycles between DMA initiation and a competing
write. They include transfer startup and release boundaries. Every
configuration is exercised on CGB-0/A/B/C in GoodBoy and SameBoy,
giving 360 paired comparisons, 90 per revision. All 162 readback bytes
(160 OAM bytes and two WRAM bytes) match in all 360 comparisons.
For a source byte A5 and competing write data 5A, representative
fixed-WRAM normal-speed results are:

| Delay (NOPs after FF46 write; decimal) | Selected OAM index | CGB-0/A | CGB-B | CGB-C |
| ---: | --- | --- | --- | --- |
| 0 | 00 | 5A | 00 | A5 |
| 1 | 01 | 5A | 00 | A5 |
| 158 | 9E | 5A | 00 | A5 |
| 159 | 9F | 5A | 00 | A5 |
| 160 | None; transfer released | All A5 | All A5 | All A5 |

At delay 160 the requested WRAM target accepts the CPU write again.
The unchanged source byte and other OAM bytes are checked too.
This phase sweep supports the existing aperture and data rules; no
retiming or new revision-specific DMA phases were necessary.

**Exhaustive data-bus check.** Four generated diagnostics test
fixed and banked WRAM at normal and double speed. Each covers all
65,536 ordered pairs of CPU-write and DMA-source data. Run all four
on each of CGB-0/A/B/C in both cores: 16 paired configurations,
32 total executions and 2,097,152 DMA transfers. All 16 paired
counter signatures match, with no unexpected source/target WRAM
modifications or checked-neighbor OAM modifications. The counts
below are *mismatches against a proposed rule* per 65,536-pair
execution (decimal), identical for all four configurations in both
emulators.

| Model | CPU wins | AND | DMA wins |
| --- | ---: | ---: | ---: |
| CGB-0/A | 0 | 58,975 | 65,280 |
| CGB-B | 58,975 | 0 | 58,975 |
| CGB-C | 65,280 | 58,975 | 0 |

Zero identifies the rule matching the complete tested data space.
The earlier Gambatte CGB diagnostic likewise retained DMA data
for all 65,536 byte pairs at each source/speed configuration.

**Hardware evidence and limits.** [which.gb v0.4](https://github.com/mattcurrie/which.gb)
documents the discovery of a WRAM/OAM DMA conflict distinguishing
CPU CGB A and B. Examination of the supplied diagnostic ROM shows
that it starts DMA from C100h (first byte 10h), writes AAh to C155h
during the transfer and tests whether the resulting FE00h byte is
AAh. This discriminates CPU-write-wins from the other candidates,
but cannot alone distinguish AND (00h) from DMA-data-wins (10h).
It also cannot establish the complete CGB-0 truth table. The two
emulators' models implement the same previously reported quirk,
so their exhaustive agreement is corroborating implementation
evidence, not independent transistor-level or physical-board
confirmation. No revision-specific netlist or published exhaustive
silicon capture was available in this investigation.

Classify these 30 raw differences as intentional revision-dependent
reference differences, not demonstrated emulation failures. The
raw OAM DMA subset remains 377/387 on each of CGB-0/A/B; CGB-C
remains 387/387. Keep the revision-specific arbitration behavior.
Future physical tests should identify the CPU package revision and
check the full data truth table, particularly CGB-0 and CGB-B.
No production source or published test expectation was modified.

CGB-E's 26 other OAM DMA LCD-numeric differences concern the
auxiliary FEA0–FEFF row decoder and readback. CGB-0/A/B/C mirror
selected address bits; CGB-D has its own decoder; CGB-E has no
writable auxiliary cell and reads back the repeated high address
nibble. The 26 CGB-E outputs agree with previously verified
SameBoy 1.0.2 CGB-E results and are not new physical measurements.
The raw OAM DMA subset is 377/387 on 0/A/B, 387/387 on C/D and
361/387 on E.

#### CGB-D/E LCD and OAM read boundaries

Five shared LCD/LY/STAT cases differ on D and six on E:

| ROM (short name) | CGB-C expected | CGB-D | CGB-E |
| --- | ---: | ---: | ---: |
| `frame1_ly_count_2_dmg08_cgb04c_out9A.gbc` | 9A | 00 | 00 |
| `frame1_m2stat_count_1_dmg08_cgb04c_out91.gbc` | 91 | 00 | 00 |
| `offset2_lyc98int_ly_count_2_cgb04c_out9A.gbc` | 9A | 9A | 02 |
| `offset3_lyc99int_m2stat_count_2_cgb04c_out90.gbc` | 90 | 00 | 00 |
| `lycint152_ly0stat_2_dmg08_cgb04c_outC0.gbc` | C0 | C1 | C1 |
| `lycint152_ly153_3_dmg08_cgb04c_out00.gbc` | 00 | 99 | 99 |

The CGB-D/E normal-speed STAT read driver retains the preceding
VBlank mode at the first line-0 read aperture, and LY can retain
153 at dot 4 on the final VBlank line. Normal-speed LY readout
after speed selection also retains the old value at a specific
LCD phase (an additional phase on E). The raw mode edges,
raster and comparator are not rephased. Gambatte's CGB-C model
matches the shared expected values. Forcing those read apertures
on late GoodBoy models restores the raw scores but breaks CGB-E
AGE cases for LCD alignment, LY (native and compatibility) and
STAT mode (native and compatibility). Keep the independently
model-labelled behavior. Direct D/E silicon traces would further
constrain the precise apertures.

The two OAM read ROMs below return 03 on D/E rather than 00 on
CGB-C. Both differences on each late model are reproduced by
SameBoy 1.0.2 configured for that model; Gambatte CGB-C returns 00.
The D/E normal-speed CPU OAM read driver retains the Mode 3
release dot independently of the already available write path.
Forcing the earlier read gate breaks AGE `oam-read-cgbE` and
`oam-read-ncmE`; the normal and compatibility OAM write tests
remain passing.

| ROM | CGB-C | GoodBoy D/E | SameBoy D/E |
| --- | ---: | ---: | ---: |
| `10spritesprline_postread_2_dmg08_cgb04c_out0.gbc` | 00 | 03 | 03 |
| `postread_scx3_2_dmg08_xout1_cgb04c_out0.gbc` | 00 | 03 | 03 |

#### CGB-E speed-switch TIMA

Eight ROMs in the `speedchange` directory differ only on E.
Each of the four suffixes below occurs in both `speedchange_`
and `speedchange2_` variants:

| Suffix | CGB-C expected | CGB-E |
| --- | ---: | ---: |
| `tima02_2a` | 03 | 02 |
| `tima02_2b` | 04 | 03 |
| `tima03_2a` | 01 | 00 |
| `tima03_2b` | 02 | 01 |

For the timer's speed-switch reset capture, CGB-E narrows the
effective aperture on DIV bits 5 and 7 from 8T to 4T; bit 3 retains
its 4T capture. These are effective T-clock sample offsets, not
measured gate propagation delays. This is local to the timer
input; the divider reset, CPU hold and APU capture remain separate.
Gambatte reproduces the CGB-C reference. SameBoy reproduces the
lower values on both C and E but fails the examined model-labelled
AGE speed-switch TIMA cases. Forcing the CGB-C aperture on GoodBoy E
makes the eight shared tests pass but breaks `spsw-tima-cgbE`.
The unmodified B/C/E model-labelled AGE tests pass on their
corresponding model. The shared-reference differences are therefore
retained.

#### Other remaining reference differences

- **Native RGB images:** the three common OBJ-palette-dependent
  failures are explained by the boot experiments above. The other
  25 CGB-D/E image differences per model require corresponding
  hardware references; the CGB-D Acid Hell mismatch is separately
  reproduced by the model-specific SameBoy comparison. No image
  post-processing is used to turn these into passes.
- **SameSuite:** explicit revision suffixes are filtered only in
  the separate reported row. Generic PCM, envelope, sweep and
  volume tests can still encode revision-dependent behavior. Early
  CGB PCM readout glitches and NRx2 write differences are known.
  The six formerly failing generic late-model cases now pass on D/E;
  their raw remaining seven cases per model have other-revision
  suffixes. The current v7 CGB-0/B/C CH1 sweep-restart readback is 142/144;
  removing the PCM mask breaks their explicitly model-labelled
  frequency-change checks. See
  [DIV-write square timing and NR10 sweep overflow](#div-write-square-timing-and-nr10-sweep-overflow)
  for counterfactuals and remaining emulator disagreements.
  Other generic early-model differences still need matching silicon
  evidence; do not alter constrained behavior solely to match a
  shared oracle.
- **Blargg 03-trigger:** the early-length counterfactual above
  shows why passing a shared expectation at the cost of matching
  early-model length tests would be a regression.
- **Mealybug:** all available model-labelled C/D captures pass.
  Unmatched SameBoy comparisons, especially cases without hardware
  references, remain differential observations.

The original CGB-0 and late-model boot/timer, IRQ/DMA and PPU findings
are represented by the model-specific paths, not by per-ROM exceptions.
No further speculative correction is warranted solely to improve the
shared-reference score. The early WRAM contention comparison is
complete at the emulator level; physical revision-labelled
measurements of its full byte-pair truth table, late LCD/PCM timing
and power-up state, plus broader gameplay and integration testing,
are the appropriate remaining work. These are verification priorities,
not a count of established emulator defects.

### Regression comparison and interpretation

The following historical matrix documents the 26 December APU timing
corrections relative to their accepted baselines. For the later mapper,
controller and warning-cleanup replay, see
[latest integrated regression](#latest-integrated-regression).

| Regression selection | Configurations | Unchanged comparisons | Accounted-for APU changes |
| --- | ---: | ---: | ---: |
| Established 28-table regression (includes 15,330 CGB numeric and 2,567 DMG executions) | 31,300 | 31,270 | 30 |
| Supplemental numeric, Mooneye, AGE and acid-image configurations | 3,430 | 3,430 | 0 |
| Wilbertpol DMG tests | 95 | 95 | 0 |
| Separate paired PCM/state comparisons | 786 | 786 | 0 |
| Paired clock-domain/frame comparisons | 309 | 309 | 0 |
| Long-running CGB stress comparisons | 54 | 54 | 0 |
| **Established regression subtotal** | **35,974** | **35,944** | **30** |
| Additional DMG-0 Mooneye comparisons | 93 | 93 | 0 |
| Additional DMG-C shared-path comparisons | 760 | 760 | 0 |
| DMG-C shared boot and AGE comparisons | 18 | 18 | 0 |
| **Total (including overlapping selections)** | **36,845** | **36,815** | **30** |

That shared CGB APU correction re-executed all 36 established
regression tables. Relative to the last fully recorded
compatibility-colorization matrix, 36,815 comparisons retain their
results and 30 SameSuite rows have accounted-for changes: 27
fail-to-pass transitions (12 in the earlier D/E correction and
15 in the shared correction), plus three still-failing
sweep-restart rows on CGB-0/B/C with changed completion clocks.
No unexpected regression occurs. The direct 420-case comparison
against the immediate accepted build confirms 308/420 to 323/420
with 274 additional matching readback bytes and no pass-to-fail
transitions. The raw reference scores remain separate from this
stability count.

All 786 paired PCM/state comparisons, 309 paired clock-domain/frame
comparisons and 54 long-running CGB stress comparisons are exact
against the immediate preceding accepted build. The earlier
compatibility-colorization change intentionally changed the RGB
output of 12 of the 309 paired clock-domain cases and left the
grayscale output, CPU/memory/clock-domain counts and PCM identical.
Those historical intended color differences are not new changes
in this revision.

The earlier post-boot APU revision intentionally changed PCM hashes
through the settled analog initialization. The subsequent HRAM/WRAM
revision introduced only deterministic residual-memory changes.
Those intentional differences from older development baselines are
retained here; they are not new differences from the immediate
pre-colorization revision.

The additional 62 hardware-reference RGB checks, 630 same-model
firmware-based RGB555 comparisons and 36 physical DMG fused/scalar
checks are separate from the established regression count. The later
17,934 initial I/O reads and 13 CGB-0 original-firmware APU comparisons
provide further evidence without altering the regression totals.
The subsequent DMA audit adds 30 matching early-revision numeric
comparisons and ten CGB-C controls, 360 exact paired phase comparisons
and 16 matching exhaustive byte-pair diagnostic signatures. These
are separate from the established regression count and the unchanged
raw CGB-04C oracle scores. That Linux Release build with
SDL3 3.4.0 succeeded and launched a compatibility-mode diagnostic
ROM under SDL's dummy video/audio drivers in a three-second smoke
run. Real host devices and the prior network integration tests
were not exercised in this headless run.

The aggregate includes overlapping configurations and known mismatches;
it is a regression-stability count, not unique passing ROMs or proof
of perfect hardware emulation.

Earlier results (for example 54 supplemental improvements during
IRQ/HDMA arbitration and six more during the VRAM write-aperture
correction) are development milestones, not additional final
passes. The final raw CGB scores supersede earlier tables.
The prior 2,594-run DMG audit included debug-rendering repeats and
RTC pages; the updated table uses the final re-executed selections.
See [README.md](README.md#test-suite-results) for the concise project
summary. Neither the ROMs nor regression harnesses, raw comparisons,
original firmware images or private traces are part of the
source-only repository.

## Integration tests

The hardware timing suites are not sufficient for testing the desktop
frontend or external peripherals.

### MMM01 multicart banking (development)

The local MMM01 audit constructs its own ROMs; no commercial ROMs or
external assets are required. The seven scenario groups check:

- Physical-order and rotated menu-first layouts, boot metadata, initial
  ROM windows, mapper reset, unmodified ROM files and ROM-only cartridges.
- Extended ROM/RAM selection, pre- and post-map write locks, bank-zero
  substitution, SRAM gating, and debugger bank reporting up to 512 ROM
  banks and 16 RAM banks.
- Multiplex banking, locked banking mode, battery persistence and reload.
- Frame-boundary disk states and rewind across mapped bank changes,
  including restoring the pre-map configuration and using a state with
  the equivalent rotated ROM.
- Loader rejection of invalid explicit MMM01 sizes; ordinary-cartridge
  recognition when a trailing candidate fails the header checksum.
- Execution of a synthetic menu that switches into an embedded game via
  a WRAM trampoline, including guest writes and 2 KiB SRAM mirroring.

The development Linux headless audit passed these seven groups. Against
the extended-SGB baseline, the 1,992-case ROM/model regression report
matched exactly (1,988 passes and four existing known failures), and
18 instrumented quiet-path runs matched decoded state, timing counters,
PCM, LCD and diagnostic outputs. Existing printer, infrared, camera,
SGB and extended-controller audits also passed, including their RTC
and link-isolation checks. A local BGB protocol peer test passed.
These are synthetic/host regression results, not physical-cartridge
validation; a fresh native Windows build and the full release audit
remain separate release checks.

### MBC6 flash cartridges (development)

The optional local MBC6 audit constructs its own ROMs and flash
images; no commercial ROMs or external assets are needed. It checks:

- Independent 8 KiB ROM/flash selection, fixed ROM windows, CPU/DMA
  mapping, independent 4 KiB SRAM banks, RAM enable, debugger access
  and battery persistence/reload.
- Flash identification, unlock cycles, buffered programming, 1-to-0
  transitions, guest-clock busy status, write protection, sector/chip
  erase, hidden-sector commands and persistence.
- State decoding rejects misaligned pending addresses and truncated
  payloads without changing live contents. Invalid flash images are
  reported and preserved instead of being silently overwritten.
- Frame-boundary state and rewind restoration of flash contents,
  partial commands and in-flight work on DMG-B and CGB-C, including
  CGB double-speed operation.

The development Linux headless audit passed these checks. Against the
MMM01 baseline, all 1,992 ROM/model cases matched exactly (1,988 passes
and four existing known failures), as did all 18 instrumented
quiet-path comparisons of hardware state, timing counters, PCM, LCD
and diagnostic output. Existing MMM01, SGB, extended-controller,
camera, printer and infrared audits passed; a synthetic BGB protocol
peer test passed as well. These are development results; the full
28,009-case audit, native Windows build and commercial/physical MBC6
validation remain separate checks.

### TAMA5 cartridge and shared RTC (development)

The optional local TAMA5 audit generates its own ROMs and clock files.
Its nine direct scenario groups cover:

- Nibble mailbox, ready handshake, ROM banks, 32-byte battery RAM,
  register-page reads/writes and non-mutating debugger access.
- Calendar carries, leap day, year rollover, 12/24-hour mode,
  timer control, raw digit masks and large offline intervals.
- SRAM and 52-byte GBR v3 RTC persistence, reload, malformed-file
  rejection and fractional offline catch-up.
- Frame-boundary save states and rewind, including both live-RTC
  policies, on DMG-B and CGB-C at normal and double speed.
- Guest-clock progression on DMG and double-speed CGB, and actual
  guest instructions using the bank-selection mailbox.

Two additional loopback integration groups compare complete hardware
state after equal guest frame counts offline and with two connected
TAMA5 peers, for both infrared and BGB link transport. They exercise
peer delays, pause and existing link exclusion for offline tools.

Development Linux headless results: nine direct groups and both
link comparisons passed. All 1,992 ROM/model cases match the MBC6
baseline exactly (1,988 passes and four existing known failures),
as do all 18 instrumented quiet-path comparisons and 18 existing
peripheral RTC hardware-state comparisons. The MBC6, MMM01, SGB,
extended SGB controller, camera, printer and infrared audits also
passed. These tests are not physical-cartridge measurements; the
full 28,009-case release audit and native Windows/commercial TAMA5
verification remain separate checks.

### Nintendo Power GB Memory (development)

The optional local GB Memory audit (`--gb-memory`) uses original
synthetic ROM and map images. It covers eight scenario groups:

- All six mapper configurations, invalid-entry fallback, MMC unlock
  and register reads, mapping disable/restore, physical ROM/SRAM
  wrapping, full-byte MBC2 RAM, DMA and debugger reads/writes.
- Macronix ID, hidden map reads/programming, gated and bypass writes,
  sector-zero protection, buffered programming, busy time, persistent
  flash and SRAM; original ROM/map files remain untouched.
- Save states and rewind on DMG-B and CGB-C at normal and double
  CPU speed, including in-progress flash programming.
- Guest-executed CGB menu reset-select into a DMG-compatible game,
  and state-load restoration of the selected mapping and CGB mode.
- Short map loading, normal ROM detection without a map, malformed
  map rejection and preservation of malformed persistent flash.
- Inferred single-game and menu-table mappings, mapper/header validation,
  padded flash, explicit ROM/SRAM offsets and isolated save partitions,
  overlap rejection, normal mapper selection for unmarked images, and
  genuine sidecar precedence even after inferred flash has been saved.

Two additional real-pacing loopback groups compare complete guest
hardware state (including programmed flash) after the same frame
count offline and with BGB and IR peers, including peer delays,
pause, and exclusion of fast-forward and save states while linked.

Development Linux headless results: all seven direct scenarios and
both link groups passed. All 1,992 pinned ROM/model results are
identical to the TAMA5 baseline (1,988 passes, four known failures),
and all 18 instrumented quiet-path comparisons are exact. The previous
MBC6 audit passed; its three saved-state archives are byte-identical
to the pre-refactor archives. The MMM01, TAMA5 (including its two RTC
link comparisons), SGB, extended SGB input, camera, printer and
infrared audits passed. The full 28,009-case release audit, native
Windows/Linux builds and physical/commercial G-MMC1 validation remain
separate checks. The precise MMC reset pulse and bus-contention timing
are not verified or simulated cycle-for-cycle.

Automatic-map follow-up: all eight scenario groups and both BGB/IR
loopback groups passed on Linux headless. The 1,992 pinned ROM/model
results were byte-identical to the preceding G-MMC1 snapshot (zero
unexpected results), as were all 18 instrumented quiet-path comparisons.
All six MBC6 scenarios passed and the three MBC6 state files were
byte-identical to the preceding snapshot. The full 28,009-case release
audit and native/commercial tests have not been repeated for this change.

### Mobile Adapter GB (development)

The optional local audit (`--mobile`) uses original synthetic CGB ROMs,
in-memory protocol fixtures and local loopback servers. It requires no
commercial ROM, internet service or external test server. It covers:

- Packet framing, checksum and acknowledgment errors, cached reply
  retries, serial clock/IRQ behavior, configuration bounds and checksum,
  session and virtual ISP transitions, idle timeout and unsupported commands.
- A guest-executed SM83 serial program receiving a session reply in WRAM.
- Frontend attach/detach/close, pause/resume, native CGB requirement,
  mutually exclusive BGB/IR/printer attachment and offline-tool guards;
  save-state and rewind recovery after disconnect.
- Actual TCP/UDP loopback transfer, both automatic guest ports and
  explicit port override, two connection slots, connection refusal,
  EOF and no duplicate TCP data on reply retransmission.
- Exact offline versus attached hardware-state comparisons after 120 guest
  frames for MBC3, HuC3 and TAMA5 RTC cartridges.
- Real worker power-cycle test: an original guest program performs
  its startup handshake, virtual ISP login and TCP connection twice.
  Loopback verifies closure of the old sockets and retention of the
  configured server port and EEPROM; a new ROM load or a compatibility
  mode reset disconnects the adapter.

Development Linux headless: all 12 initial process runs passed. The 1,992
pinned ROM/model results are byte-identical to the automatic GB Memory
baseline (1,988 passes, four known failures, zero unexpected results).
All 18 instrumented quiet-path comparisons are exact. The existing
GB Memory (including automatic mapping and BGB/IR loopback), MBC6,
TAMA5, printer and infrared audits passed.

Power-cycle retention follow-up: all 13 Mobile Adapter process runs
passed, including the new guest boot/socket test and three exact RTC
state comparisons. All 1,992 pinned ROM/model results and 18 instrumented
quiet-path comparisons remain exact against the preceding Mobile Adapter
snapshot.

The additional optional `--mobile-profile` audit covers configurable
DION/email/SMTP/POP3 fields and persistent EEPROM (10 process runs):
separate-process reopen, raw 0x19/0x1A data and retransmission,
transactional updates, invalid/corrupt/stale file protection, and
worker-driven guest serial writes across power cycles and ROM changes.
It also compares complete RTC-bearing hardware state for MBC3, HuC3 and
TAMA5 with and without the adapter attached after 120 guest frames.

Development Linux headless: all ten profile process runs passed.
All 1,992 pinned ROM/model results are byte-identical to the supplied
Mobile Adapter baseline (1,988 passes, four known failures, zero
unexpected results). All 18 instrumented quiet-path comparisons are
exact (quiet counters, state, PCM, LCD and diagnostic output).

The optional `--mobile-packet` audit exercises the complete packet-body
range, checksum wraparound, reserved header bytes, invalid upper length
bytes and recovery, response retransmission without duplicate traffic,
synthetic SMTP DATA transfers of 253 and 254 network bytes, and exact
UDP receive boundaries (including non-truncated rejection of 255/256-byte
datagrams). It confirms trace metadata without recording payloads.

Development Linux headless: all three packet-boundary process runs passed.
The 1,992 pinned ROM/model results are byte-identical to the protocol-
tracing baseline (1,988 passes, four known failures, zero unexpected
results); 18 quiet-path comparisons are exact with tracing on and off.
The MBC3/HuC3/TAMA5 RTC state pairs, 180-frame adapter inactivity
boundary, EEPROM, BGB, printer, infrared, camera, SGB, MMM01 and
MBC6 checks passed. The native Windows SMTP reproduction remains
a separate verification step.

The optional `--mobile-mail-trace` audit tests the v2 diagnostic observer
with fragmented/coalesced command and reply streams, per-slot state,
dot-stuffing, CRLF/non-CRLF termination, incomplete and error responses,
bounded queues and unsupported authentication. Loopback POP3 tests run
with tracing enabled and disabled; they check identical guest-visible
data, no duplicate sent commands on retransmission, ACK classification,
console-output observation/teardown and absence of synthetic secrets
in the trace.

Development Linux headless: all three mail-trace process runs passed.
The 1,992 pinned ROM/model results and 18 instrumented quiet-path
comparisons match the packet-boundary baseline exactly, including
tracing on/off. All three RTC hardware-state pairs, Mobile Adapter
packet/profile and exact inactivity tests, BGB, printer and infrared
checks passed. The Mobile Trainer/REON reproduction on native Windows
remains outstanding; the diagnostic extension does not change behavior.

Native Windows/Linux desktop builds, commercial game/replacement-server
interoperability, physical modem timing and the full 28,009-case release
audit remain separate validation steps. The test servers in this audit
do not implement a commercial online service.

### MBC30 cartridge banking

MBC30 uses the MBC3 cartridge type codes; it is inferred when an
MBC3-family ROM has more than 128 physical ROM banks or the RAM header
declares more than four banks. It is not a CGB CPU mode. The same cartridge
decoder is used by physical DMG, CGB compatibility mode and native CGB.
The valid capacity is up to 256 ROM banks (4 MiB) and eight RAM banks
(64 KiB). Bank register zero selects ROM bank one before physical mirroring.

| Check | Result |
| --- | --- |
| MBC3 Tester, DMG-B | 255/255 nonzero ROM bank choices; all 23,040 shade pixels match the supplied success reference (previously 1280 differing pixels). |
| MBC3 Tester, CGB-C compatibility | All 23,040 normalized shade pixels match; the RGB reference uses a different green palette entry, so raw RGB differs at 3,825 pixels. |
| Original guest mapper diagnostics | 8/8 on GoodBoy, Gambatte and SameBoy (two standard MBC3 layouts, six extended layouts). |
| Direct mapper assertions | 342,734 checks passed, including every ROM selection, every SRAM/RTC selector, RAM gating, DMA ROM reads, and SRAM/RTC persistence. |
| Integration-time regression fingerprints | 25,106/25,106 available configurations unchanged (3,542 DMG, 675 CGB compatibility, 20,889 native CGB); 291 baseline endpoints were also freshly replayed. |

The earlier mapper integration replay excluded 42 then-unavailable
configurations (36 synthetic clock-domain and six CGB acid-hell cases).
The latest 27,383-configuration replay includes six native CGB acid-hell cases; see
[latest integrated regression](#latest-integrated-regression).
These are unchanged-result counts, not a claim that all configurations
pass their hardware oracles. The published raw hardware-reference totals
retain their original meaning.

To repeat the mapper validation, run the upstream MBC3 Tester and check
the final bank grid, then use an MBC3-family header with either more than
2 MiB of ROM or RAM size code 05 (64 KiB). Verify ROM selectors 00, 01,
7F, 80 and FF; write distinct patterns to all eight 8 KiB SRAM banks;
and verify that the RTC selectors 08--0C remain separate from SRAM.
Close cleanly, verify the 65,536-byte save and reload every bank.
A timer-equipped cartridge with no external RAM must still permit RTC
access. Tests not using a clock must not accidentally enable one.

The extended selector decoding (RTC-equipped: low nibble; without RTC:
low three bits), and undriven unpopulated RAM selections on RTC-equipped
MBC30, follow the Gambatte reference model. The total capacity is
documented by the Open Game Boy Documentation Project and the physical
Japanese Crystal cartridge is documented by the Game Boy Hardware
Database. Unusual undersized/oversized cartridge layouts and all
undocumented selector aliases have not been independently probed on a
physical MBC30. Ordinary MBC3 behavior is unchanged.

### MBC7 cartridge device

MBC7 (type 22) has a 7-bit ROM bank latch, two independent register-enable
latches, a 256-byte (128 x 16-bit) 93LC56 Microwire EEPROM and a two-axis
accelerometer. MBC7 register addressing follows Pan Docs; EEPROM
transactions, write protection, deselection and programming status follow
the Microchip legacy 93LC46/56/66 datasheet. The nominal programming
durations selected for the model are 4 ms per word, 8 ms for ERAL,
and 16 ms for WRAL. They are typical datasheet values, not measurements
from a physical Game Boy cartridge. EEPROM data is stored as little-endian
words in a 256-byte .sav file; serial words are transmitted MSB-first.
No host wall-clock or per-cycle EEPROM tick is used.

| Check | Result |
| --- | --- |
| Original guest mapper diagnostics | 22/22: all four DMG models at normal speed and all six CGB models at native normal speed, native double speed and compatibility mode. |
| Direct device assertions | 55,942 passed, including every ROM selection, all EEPROM words and aliases, both register gates, mirrored sensor registers, incomplete commands, write protection, busy deadlines, sequential READ wrap, WRAL/ERAL, save/reload and frame-clock rollover. |
| Existing MBC3/MBC30 diagnostics | 80/80 guest configurations and 342,734 direct checks passed; MBC3 Tester still matches the DMG reference at all 23,040 pixels. |
| Integration-time timing regressions | 25,106/25,106 available configurations match the previous revision, including 293 freshly replayed pre-change endpoints. No new differential failures. |

That integration-time differential regression covered 3,542 DMG,
675 CGB compatibility and 20,889 native CGB configurations. The earlier
26,522-configuration integrated replay preserved all endpoints, and the warning
cleanup added a focused EEPROM recheck (28,534 assertions across 22
model/mode configurations) and 20 separate guest latch diagnostics.
See [latest integrated regression](#latest-integrated-regression).
These unchanged outcomes do not replace the raw hardware-reference
scores above.

For new mapper validation, check both enable sequences, bank zero and
bank 127, register address aliases, initial 8000 sensor latches, reset/latch
ordering and the separation between sensor input and latched values.
Exercise all EEPROM command classes, including programming while disabled,
incomplete commands and partial data, the dummy READ zero, repeated clocks,
a complete array read with address rollover, and CS-triggered programming.
Poll DO with CS asserted without advancing SK, and verify that double-speed
CPU operation doesn't shorten the device's emulated-time busy interval.
Close cleanly after the write completes and verify the 256-byte save.

The nominal accelerometer conversion is 81D0 plus 70 (hex) per g,
rounded to a 16-bit value. The initial latch is ready for one capture;
writing 55 rearms it and resets both visible values to 8000. Motion
input from SDL is published through the existing frame-boundary input
mailbox, without changing guest register timing. The physical
sensor settling/noise during PHI interruption, exact saturation behavior,
undocumented controller aliases and exact physical EEPROM programming
duration await hardware verification. An unfinished programming cycle at power-off conservatively
preserves the previous word/array contents.

### MBC7 host motion regression

The SDL3 motion implementation leaves `mbc7.cpp`, the mapper bus,
hardware scheduler, APU, frame pacer and link code unchanged. The host
samples motion on the presentation thread and publishes the latest
complete X/Y pair under the existing input lock. The worker transfers the
pair to the mapper at the normal guest frame boundary; only the guest's
55/AA latch sequence changes the visible cartridge values.

Initial motion integration validation on Linux (GCC, SDL 3.4.0, Release):

| Check | Result |
| --- | --- |
| SDL3 virtual joystick / accelerometer integration | 86/86 assertions, including units/sign, neutral, radial dead zone, diagonal limit, priority across pads, auto/stick/sensor/off, hotplug and ordinary key/D-pad coexistence. |
| MBC7 direct device checks | 55,942/55,942 passed on the then-current desktop objects. |
| MBC7 guest diagnostics | 22/22 matched their previous passing endpoints. |
| Initial available differential timing suite | 25,106/25,106 unchanged across DMG, CGB compatibility and native CGB; 293 baseline endpoints freshly replayed. |
| Kirby Tilt 'n' Tumble | CGB-C, 1,800 guest frames with double speed active throughout; completed balance calibration, title/file selection, entered Level 1-1, and moved in all four directions. |
| Sensor versus stick gameplay | All 26 corresponding rendered frames and sampled guest coordinates/PCs identical for the scripted equivalent accelerations. |
| Stick flick | A five-frame full-up tilt followed by five frames full-down caused a visible jump with a separate shadow and landing; neutral control did not jump. |
| Desktop smoke test | SDL dummy video/audio device startup and clean 256-byte EEPROM save. |

This is a deterministic frontend/guest integration test using SDL's
virtual gamepad API and the supplied game ROM, not a physical controller
measurement. The game harness removes only real-time frame pacing and uses
the actual motion sampling and worker input code; a separate desktop smoke
test exercises the unmodified host pacing path. The differential regression
ran the production scheduler and frame input code with host pacing
disabled. The earlier integrated run included 26,522 unchanged endpoints
and additional SDL mapping, motion-axis and actual MBC7-register checks
(79/79, 125/125 and 178/178), with 40,000 randomized virtual-controller
frames. See [latest integrated regression](#latest-integrated-regression)
for coverage and sanitizer results. Physical controller orientation,
driver support, analog response and real-cartridge sensing still warrant
manual hardware testing.

References:
- [Pan Docs MBC7](https://gbdev.io/pandocs/MBC7.html)
- [Microchip 93LC46/56/66 datasheet](https://datasheet.ersaelectronics.com/static/datasheets/microchip-technology/microchip-technology-93lc56-p.pdf) (legacy LC family)
- [Game Boy Hardware Database: MBC7](https://gbhwdb.gekkio.fi/cartridges/mbc7.html)

### HuC1 and cartridge infrared

HuC1 (type `FF`) decodes six ROM and two SRAM bank bits, with bank
zero valid in the switchable ROM window. The fixed window stays at
bank zero. GoodBoy follows the published HuC1 research's IR/SRAM
distinction: low-nibble selector `E` selects infrared, with writable
SRAM in the remaining selections. The low-nibble aliasing and reset
state are modeled assumptions; HuC3's documented read-only mode 0
is not evidence for the same behavior on HuC1.

In the initial HuC1 validation, synthetic guest ROMs initialized SRAM
to `35`, wrote `6A` after selecting a bank/device mode, and read the
external window. The 32 selector values were `00–0F` and `F0–FF`.
Results grouped by their low nibble (hexadecimal):

| Selector | GoodBoy | SameBoy 1.0.2 | Gambatte (local core) |
| --- | ---: | ---: | ---: |
| 0 | 6A | 6A | 35 |
| A | 6A | 6A | 6A |
| E (dark IR) | C0 | C0 | C0 |
| Other | 6A | 6A | A0 |

GoodBoy and SameBoy matched the documented-model expectation in all
32 cases; Gambatte matched four selections and aliases (A/E).
Gambatte treats selector 0 as read-only and other non-A/E selectors
as disabled. Its `A0` is a result of this specific bus sequence,
not a universal open-bus constant. This is a comparison of
implementations against published research, not a new physical
HuC1 truth-table measurement.

The initial HuC1 direct test passed **450,851 assertions** across
22 configurations (four physical DMG models, six CGB compatibility,
six native CGB normal-speed, six native CGB double-speed) plus
supplementary small ROM/SRAM mirroring, no-SRAM and persistence cases.
It covered all 256 ROM selector bytes and all 256 mode/RAM selector
bytes, every offset of the infrared register window in dark/light,
CPU and DMA-decoded reads, independent built-in CGB RP state,
transmitter edge timestamps, duplicate suppression, detach and the
full 32 KiB disk save/reload. The independent guest diagnostic passed
20/20 ROM/model configurations, including double-speed transitions
in the CGB-aware diagnostic.

The common cartridge IR interface uses separate incident-light and
LED state; HuC1 reads `C0` for dark and `C1` for light, and writes bit
0 to drive the LED. The interface timestamps output transitions in
8,388,608 Hz master periods on either console family. It is not the
built-in CGB RP device and does not automatically self-reflect. No
physical optical accessory or real optical transport was tested.

Reference basis:
- [HuC1 cartridge research (2015)](https://jrra.zone/blog/huc1.html)
- [Game Boy Complete Technical Reference](https://gekkio.fi/files/gb-docs/gbctr.pdf),
  cartridge controller chapter.

### HuC3 MCU, RTC and alarms

HuC3 (type `FE`) has 7-bit ROM and 4-bit RAM bank selectors, with
bank zero permitted. Compare read-only mode `0`, writable mode
`A`, mailbox modes `B–D` and infrared mode `E`. The external mirror
must route accesses to the cartridge device rather than conventional
SRAM. The MCU includes separate command/response latches, an address
counter, 256 nibbles of storage, non-incrementing and incrementing
read/write commands, busy/ready semaphore, guarded time writes and
time latching.

The nominal MCU command completion is four 32,768 Hz crystal periods
after the next crystal phase. This is a modeled service interval,
not a cycle-verified execution of the original MCU firmware. The RTC
provides minute-of-day and day count; stored invalid minute values
retain the observed/modelled write behavior until advancement.
The HuC3 calendar normalizes at 1440 minutes and wraps at 4096 days.
It uses the original shared RTC divider and direct clock advancement
described below.

Nine focused protocol probes were compared at the initial HuC3
integration with the local Gambatte and SameBoy 1.0.2 builds.
Subsequent HuC3 work retained GoodBoy's observed results. Values
below are hexadecimal; the non-reselect handshake's `DD` is the
diagnostic timeout marker, not a mapper register value.

| Probe | GoodBoy | Gambatte | SameBoy |
| --- | ---: | ---: | ---: |
| Non-incrementing write | 05 | 00 | 00 |
| Read-only RAM | 35 | 35 | 35 |
| Polling handshake without reselect | E1 | DD | 01 |
| ROM bank zero | 00 | 00 | 00 |
| Invalid RTC set | 00 | 02 | 00 |
| Valid RTC set | 02 | 02 | 00 |
| Status does not protect scratch | 09 | 00 | 01 |
| Status after mode reselect | E1 | E1 | 01 |
| Uncommitted response | E0 | E2 | 01 |

These narrow probes compare implementations and the published
cartridge protocol, not hardware-certified scores for the other
emulators. Eight initial clock boundary comparisons with Gambatte
also matched (zero, last minute, just before/after minute rollover,
before/after midnight, 4096-day rollover and a longer multi-day
interval). The final GoodBoy direct clock checks retain these results.

#### Alarm behavior and speaker

HuC3 ordinary alarm records contain a minute, day and tone selector.
The model uses the published later cartridge investigation:
- Enabled one-time alarms compare the full 12-bit day.
- Repeating `9xx–Fxx` day encodings compare the low eight day bits
  and advance by one to seven days while preserving the upper flag
  nibble. A terminating record can repeat.
- Powered alarms require MCU register `07` bit 0; offline progression
  updates alarm records and scratch state without replaying old sound.
- Triggering clears scratch `00–06` and updates the last-alarm
  pointer. Two armed extended-E commands preview the first alarm.
- Automatic sound does not lower an idle semaphore; a new command
  waits behind the tone. Manual preview keeps the semaphore busy
  until the tone completes.
- Time setting does not automatically shift programmed alarms.

The cartridge speaker is a bounded host PCM overlay after the
console's filtering, before stretching/recovery. The native APU
state and PCM are untouched. Built-in tones use generic approximate
beeps, custom pointers and header readback are recognized but custom
tone playback was not implemented in the original alarm baseline (see the
1.6.0 refinement below); unknown extended/calendar alarm records remain
unsupported. Exact firmware command latency, crystal phase following
a time write, tone waveform, pitch, duration, level, overlapping tone
priority and some extended register/list semantics are unmeasured.
The prolonged busy period inherits the approximate duration of the
tone. No actual cartridge buzzer or physical MCU fixture was tested.

The final original-baseline RTC revision passed:
- **450,453** HuC3 banking, MCU, RTC and persistence assertions over 22
  hardware/mode configurations plus supplementary persistence/mirroring.
- **88,667** alarm assertions over 22 configurations, including
  all seven repeat periods, offline alarm effects, deferred commands,
  audio overlay at 48,000 and 32,768 Hz, and unmodified native PCM.
- **20/20** original MCU guest diagnostic configurations and **20/20**
  separate preview/semaphore alarm guest configurations. The two
  header variants were exercised across all ten physical models,
  including actual KEY1/STOP transitions into native double speed.

Reference basis:
- [HuC3 mapper and MCU protocol](https://eldred.fr/pandocs/HuC3.html).
- [HuC3 physical-cartridge investigation](https://gbdev.gg8.se/forums/viewtopic.php?id=744)
  and [later register/alarm investigation](https://gbdev.gg8.se/forums/viewtopic.php?id=744&p=2).
- [Game Boy Complete Technical Reference](https://gekkio.fi/files/gb-docs/gbctr.pdf).

#### Commercial cartridge smoke tests

During the preceding HuC3 alarm and ownership work, five paired
scripted runs of 1,801 frames each (about 30 emulated seconds) compared
the candidate with its preceding revision. Robopon Star (HuC3) ran
on DMG-B and native CGB-C; Japanese Pocket Bomber Man (HuC1) ran on
DMG-B and CGB compatibility; US Bomberman (MBC5) was an additional
native CGB control. All 25 captured framebuffer checkpoints and
recorded final endpoints matched within the same model. The Japanese
Bomberman supplied SRAM was also loaded explicitly in two earlier
paired smoke runs; all hashes/checkpoints matched. These are
historical headless runs, not full playthroughs, direct verification
of commercial alarm menus, or a fresh gameplay replay of the final
RTC baseline restoration. Commercial ROMs, save data and captured
artwork are not bundled.

### Shared RTC implementation and persistence

The RTC uses the original pre-HuC3 divider and offline Q0.32 fractional
arithmetic. Checkpoint and pacing timestamp handling also accounts for
a partial guest frame at shutdown. The core supplies the
completed 4,194,304 Hz cartridge clocks directly to
`rtc_advance_clocks(clocks, true)`; there is no RTC frame cursor.
Normal and double-speed CGB both advance this domain by LCD dots.
HuC3 adds a whole-second remainder to generate minute carries using
the generalized counter rollover arithmetic. Its master timestamps
only order commands and alarms, not RTC time progression.

`rtc.cpp` alone owns the calendar, fractional state, timestamps,
offline progression and file I/O. Both RTC variants use one save
function and one load function. HuC3 receives outputs and submits
calendar writes; it does not mirror the live calendar or own a
wall-clock anchor.

The preceding integrated implementation passed the 20,000-operation
original-versus-extended MBC3 comparison and 347 shared-RTC assertions
listed above. The subsequent direct-clock/GBR v3 correction passed
**14,108 targeted assertions**, including 1,000 repeated 125 ms
offline intervals for each RTC variant (125 exact seconds),
1,000 irregular nanosecond intervals for each compared against the
original fractional arithmetic, guest clock-only progression, pacing
anchors, backwards wall adjustments, halt, rollover, MCU timestamp
writes, migration and malformed-file rejection. The subsequent
rejection-diagnostics and shutdown correction passed **14,174 targeted
assertions**. The complete reconstructed 27,383-configuration guest
matrix was rerun on the final revision; all endpoints are unchanged.
Host shutdown and restart receive the separate tests below.

| GoodBoy RTC format | Size | Compatibility |
| --- | ---: | --- |
| MBC3/MBC30 GBR v1 | 23 bytes | Read; upgraded to v3 on save |
| MBC3/MBC30 GBR v2 | 31 bytes | Read; upgraded to v3 on save |
| Shared GBR v3 | 31-byte clock record plus actual RTC register bytes (HuC3: 116 additional bytes; TAMA5: 21 additional bytes) | One reader/writer; unchanged clock-field offsets, no mapper ID or separate header |

The current format preserves two different fractional values from the
original clock record: the unsigned Q0.32 guest divider remainder at
byte offset 23, and the nanosecond part of the Unix timestamp at byte
offset 27. The wall timestamp is subtracted from the current wall time;
only the resulting elapsed interval is added to the guest divider
remainder. The fraction in the timestamp is therefore not a second
guest phase. The offline calculation is shared and unchanged.

Only GBR headers are accepted. A missing file is a normal new-save
case. An existing unreadable or malformed file is rejected with a
diagnostic explaining the reason, without committing invalid RTC state;
subsequent saving is blocked rather than overwriting the rejected file.
Calendar values are owned by the RTC, not duplicated in MCU RAM.
HuC3 stores its canonical live/latched calendar in the common clock
payload and actual RTC alarm registers as packed nibbles following it.
The cartridge header determines how many RTC registers exist, so no
type or length tag is serialized. Derived readout aliases, calculated
alarm-list bounds and transient MCU mailbox, index, response, pending
commands and speaker state are not persisted. The RTC alarm table is
internal to the clock controller, separate from external SRAM. The
raw SRAM/EEPROM file and cartridge save path remain unchanged.

The RTC filename appends `.rtc` to the complete ROM filename
(`romname.gb.rtc` or `romname.gbc.rtc`). Only the full filename is
consulted, both when loading and saving. This format is GoodBoy-specific.
The shutdown timestamp correction does not change the format or require
conversion of valid existing saves.

#### RTC shutdown checkpoint and frame pacing

The original issue was not double-counting the two saved fractions.
The worker executes guest clocks before releasing their frame to the
host. At a normal paced frame boundary, `rtc_checkpoint()` samples
the clock and `rtc_pacing_complete()` subsequently associates the
already-executed state with the scheduled delivery timestamp. If the
worker exits partway through the next frame, an ordinary final
checkpoint can assign an earlier wall time to a state whose guest
clocks are already ahead. The difference is then added again as
offline elapsed time on the next load.

The corrected persistence path derives the shutdown timestamp from
the last frame-delivery anchor plus the completed partial-frame dots
at 4,194,304 Hz. Actual frame release is recorded separately from the
scheduled timestamp to distinguish wakeup jitter from genuinely late
execution. If execution is late or a peer wait invalidates the
projection, the established checkpoint behavior is retained. The
existing frame counter is used only to label the already-completed
guest state; neither a second RTC cursor nor wall-based runtime
advancement is introduced. If necessary, shutdown waits until the
projected time before writing the file, with no guest clocks running;
a halted RTC does not require that wait.

See [the architecture description](ARCHITECTURE.md#rtc-shutdown-checkpoint-and-frame-pacing)
for the exact host/guest boundary and ownership rules.

##### Controlled lifetime tests

The final candidate passed 53 paired shutdown scenarios and 53
immediate reloads with the production guest core and frame pacer.
The host steady clock, wall clock, execution cost and sleep overshoot
were controlled for these tests. The scenarios cover MBC3 and HuC3
on DMG and native CGB double speed (including speed-switch hold),
as well as MBC3 in CGB compatibility mode. Before/after runs retained
the same guest RTC registers, divider phase, completed clocks and
pacer targets. No corrected save had a timestamp in the future when
shutdown returned.

| Scenario | Prior maximum absolute offset | Corrected maximum absolute offset |
| --- | ---: | ---: |
| Exit before first completed frame | 2.840 ms | <2 ns |
| Partial frame after three frames | 2.623 ms | <2 ns |
| Late in a partial frame | 14.199 ms | <2 ns |
| Exit during frame pacing | 1.748 µs | <2 ns |
| Small partial frame after sleep overshoot | 0.391 ms | <2 ns |
| Larger partial frame after sleep overshoot | 1.786 ms | <2 ns |
| Deliberately slow host | 35.981 ms lag | 35.981 ms lag |
| Injected 500 ms final-frame stall | 497.377 ms lag | 497.377 ms lag |
| Stall followed by recovery | 4.996 ms | 5.926 ms |
| Halted RTC or no guest clocks | 0 | 0 |

The normal controlled cases have a worst absolute timestamp error of
1.776 ns; the worst immediate-reload quantization error is 19.112 ns.
The largest measured additional **host-only** shutdown wait is
14.199 ms, less than one nominal frame. The stall-then-recovery case retains the outstanding delivery-time
debt (its absolute offset increases slightly) rather than converting
it into guest clock advancement. Eight injected peer-wait cases preserve the prior
save bytes, guest clocks and pacing endpoints; they are synthetic
wait-signal tests, not live BGB sessions.

A separate real-wall-clock-only persistence test performed 100
save/reload cycles for each RTC implementation with no guest clock
advancement. Accumulated error was −0.070610 µs for MBC3 and
+0.543900 µs for HuC3, consistent with the preserved fractional
arithmetic rather than a duplicated timestamp fraction.

##### Real desktop restarts

The Linux Release SDL application was exercised with no-write RTC
diagnostic ROMs, dummy audio/video devices and real host clocks and
waits. The 48 clean process exits are interleaved before/after
measurements: six launches for each revision and configuration.
The offset is the change in guest clock (including its saved
fraction) relative to the persisted wall timestamp; positive means
the guest has gained time.

| Configuration | Prior accumulated offset | Corrected accumulated offset |
| --- | ---: | ---: |
| DMG MBC3 | +8.326 ms | −0.665 ms |
| Native CGB double-speed MBC3 | +23.926 ms | −0.836 ms |
| DMG HuC3 | −2.648 ms | −2.213 ms |
| Native CGB double-speed HuC3 | −1.041 ms | −0.879 ms |

The measurements do not show zero host timing error. They demonstrate
removal of the systematic partial-frame overcounting, while small
sampling and scheduling differences remain.

**Windows manual verification:** Pokémon Gold was tested by a
developer across repeated restarts of the corrected build. Its RTC
continued to track system time. Minor forward and backward deviations
were observed without noticeable cumulative drift. This is a practical
game/save verification, not a measured Windows timer-accuracy
benchmark; the contribution of individual host-timing sources was not
isolated. The final automated matrix and lifecycle measurements were
performed on Linux.

### RTC and cartridge persistence

Run `rtc3test` on a disposable cartridge copy. Select and complete Basic
Tests, Range Tests and Sub-second Writes. The nominal durations are 13,
8 and 26 emulated seconds respectively; wait for each result screen.

Check the register masks, invalid-value rollover, overflow stickiness,
halt/resume, latch behavior and sub-second write timing against the suite
documentation. The basic tick test expects 1000 ms within 1 ms; the
sub-second tests use a 1.5 ms tolerance.

For the current emulated-clock implementation, additionally:

- Verify RTC advancement in emulated time, including HALT/STOP, independently
  of the guest CPU's DIV reset.
- Compare a paced run to a host stopwatch; log the initial offset, elapsed
  duration, final offset, and actual emulated clock count if available.
- Repeat short clean shutdown/restart cycles, including quits during a
  partial frame and during frame delivery, and different fractional second
  phases. Check that offline time is included once and that restarting
  does not cause cumulative drift. Include a longer offline interval.
- Compare the saved live/latched state, Q0.32 remainder and Unix timestamp.
  Check that an orderly shutdown does not publish an anchor in the
  future, that genuine host stalls retain the originally executed guest
  clock count, and that halted RTCs do not incur a projected-delivery wait.
  When instrumenting this path, retain the actual frame-pacer targets
  and distinguish scheduled delivery from actual host wakeup.
- Check both MBC3/MBC30 GBR v1 (23 bytes) and v2 (31 bytes) `.rtc` files,
  upgrading each to the shared GBR v3 on a subsequent
  save. Check the same GBR v3 format for HuC3, and verify that
  non-GBR headers are rejected.
  Check the fractional phase and wall timestamp together, including
  second/minute-boundary crossing, the MBC3 halted-clock case, and
  HuC3 alarm effects across a reload.
- Test missing, truncated, invalid and future-dated RTC files on disposable
  data. A genuinely missing file should be created on save. An existing
  rejected file must remain byte-identical across shutdown, with the
  rejection reason and blocked save reported. Verify validation before
  live-state mutation; a backward host adjustment must not rewind the
  cartridge clock.
- Verify battery save/reload and mapper bank boundaries independently of
  RTC timing. Include mismatched ROM size headers, and verify that the
  actual file length and warning behavior are correct.

A stable wall-clock comparison is expected only if the host can sustain
the target emulation speed. Distinguish host pacing drift from incorrect
guest clock accounting and persistence. Do not compensate by adding or
dropping guest hardware ticks.

### Serial and BGB link

Test serial with no transport connected first: transfer start/restart,
internal/external clock selection, eight shifted bits, DIV-induced edges,
SB/SC readback and the serial interrupt. On native CGB also exercise
both SC bit 1 selections, KEY1/STOP in both directions, and SC/SB
accesses around the final bit and interrupt. The nominal bit rates are:

| Master CPU speed | Slow serial | Fast CGB serial |
| --- | ---: | ---: |
| Normal | 8,192 bit/s | 262,144 bit/s |
| Double | 16,384 bit/s | 524,288 bit/s |

A passive receiver must use the master's bit period even if its own CPU
speed or SC speed selection differs. Network transport should never
invent guest bit edges. The BGB wire timestamp frequency is 2,097,152 Hz
in both CPU speeds (base LCD dots divided by two); a CPU T-cycle/2
conversion would be wrong in double speed.

Then test GoodBoy-to-GoodBoy and GoodBoy-to-BGB via the BGB protocol.
Use two separate terminals with disposable cartridge copies and separate
save paths. For a localhost listener:

```sh
./GoodBoy -rom "player1/game.gb" -bgb-listen 127.0.0.1:8765
```

For the connecting GoodBoy instance (start it after the listener is ready):

```sh
./GoodBoy -rom "player2/game.gb" -bgb-connect 127.0.0.1:8765
```

Alternatively configure BGB to connect to the same endpoint. Test both
link directions and both guest serial clock roles; TCP client/server roles
are not necessarily the same as the guest's serial master/slave roles.

Check exchanged bytes and serial IRQ counts, sustained multiplayer (e.g.
Tetris, using your own ROM), heartbeat synchronization, delayed replies,
disconnect, reconnect and clean shutdown. Listen for audio crackling,
stuttering or dropout both during connection and sustained operation.
Repeat with ordinary host pacing and under controlled CPU load.

Prior headless GoodBoy/GoodBoy protocol tests verified four old/new peer
combinations with 64 bytes and 64 serial IRQs per peer. That does not
replace a live Windows SDL audio or BGB interoperability run.

#### Recorded serial network verification

These are recent integration observations on the CGB networking/infrared
code, separate from the disconnected ROM matrix. The live BGB traces
were provided by a tester; they were analyzed for byte values, packet
control flags and timestamps. They are not a full BGB conformance suite.

| Test | Result |
| --- | --- |
| Real localhost GoodBoy ↔ GoodBoy (five probe pairs) | 600/600 byte exchanges; normal/fast/double-speed sweep, 512-second offset, artificial 100 ms stall, tight double-fast, and DMG ↔ DMG. |
| Additional GoodBoy ↔ GoodBoy spacing probes | 720/720 bytes across six sessions. |
| BGB internal-clock master → GoodBoy external-clock slave | 120/120 bytes in speed sweep, including deferred passive requests. |
| GoodBoy internal-clock master → BGB external-clock slave | 720/720 bytes in six spaced runs; all data values correct and no inactive replies. |
| Earlier tight GoodBoy → BGB speed sweep | 26/27 replies active; third fast byte explicitly rejected (INACTIVE); connection remained alive. |
| GoodBoy ↔ BGB connected before ROM load (DMG-B, Tetris) | **PASS** — verified in the Windows GUI; connection retained after ROM load. |
| GoodBoy ↔ BGB on Windows, release 1.1.0 candidate | **PASS** — maintainer verified. |
| GoodBoy ↔ BGB-compatible localhost wire peer | **PASS** — link pause/resume and fast-forward exclusion. |
| GoodBoy ↔ BGB 1.4 local protocol peer (1.3.0 candidate) | **PASS** — 29 December 2026; connection before ROM load, bidirectional pause, Preferences, IR/printer and offline-tool exclusion. |

**Last tested with the BGB application:** 28 December 2026.
The 29 December 2026 check exercised an independent TCP protocol peer,
not the BGB executable.

The successful live BGB slave sessions included a spaced four-mode
sweep, three normal-speed fast-serial gaps, and double-fast transfers
to normal- and double-speed receivers. The shortest successful
tested fixed guest request interval was 1,452 base dots (346.18 µs);
the earlier failed mixed sweep used 632 dots (150.68 µs). Several
successful packets arrived faster in wall-clock time than the rejected
packet. This points toward guest receiver turnaround rather than
network latency, but the exact threshold and whether the preceding
slow-to-fast transition contributed are not established.

The double-speed tests indicate the peer timestamp retains the base-dot
rate. Observe both continuous clock reports and serial-event timestamps,
modular rollover and reference acquisition. TCP listener/client roles
remain independent of guest serial master/slave roles. Do not introduce
extra guest clocks or guaranteed artificial inter-byte delays merely to
work around another emulator's passive scheduling.

#### DMG passive re-arm regression (release candidate)

A real localhost probe exposed an inactive reply when the next master
request reached a DMG receiver just after its eighth bit, but before the
guest's external SC re-arm. This can occur when host scheduling bunches
packet delivery even at slow serial speed. The transport now retains the
existing bounded post-completion eligibility on DMG as well as CGB. It
does not change guest serial edges, DIV timing, the reply deadline, or
the guest/pacing credit limits. A new SC write still consumes or cancels
the opportunity; an absent re-arm still yields an inactive reply.

The original 64-byte guest probes check every incoming byte and serial
IRQ request, in addition to the protocol trace. With a controlled 20 ms
receiver host stall, the unmodified snapshot completed 1/12 DMG sessions
under a fixed-deadline headless driver; the candidate completed 12/12 on
the first run and 11/12 on a repeat (one separate peer-credit rejection).
Under the production frame-pacer delivery floor, with zero audio recovery
budget, the equivalent before/after comparison improved from 4/12 to
12/12. The seven ordinary DMG/CGB clock-role and speed pairs completed
7/7 on the candidate. A negative probe on each family confirmed that a
slave which never re-arms cannot receive a second byte or IRQ. A scripted
20-second Tetris multiplayer session under the capped driver recorded
809 requests and 809 active replies. These are localhost headless tests, not independent
BGB interoperability, desktop/audio tests or a completed game match.

### CGB infrared (RP)

Exercise RP (`FF56`) with CGB-native hardware revisions, not just a
cartridge whose header advertises Color support. Test all write values,
bits 7/6 read-enable gating, active-low input bit 1, LED output bit 0,
warm and cold reception, recovery in darkness, sustained illumination,
short pulses and normal/double-speed transitions.

On CGB-0 through D, the disconnected dark/reset readback is 3Eh; CGB-E
uses 2Eh in the model. In DMG and CGB compatibility mode the register
readback is FFh and the optical receiver is inaccessible. Register
semantics, output hooks and lazily settled receiver state can be
tested with core instrumentation, without a network or GUI. External
light events must be applied on the emulation worker at an appropriate
master-clock boundary. There is no IR transport over BGB.

The original nominal envelope used 8,388,608 Hz master periods, with a
20,140-period cold rise, 240-period warmed rise and 31,500-period
detection window under sustained illumination (approximately 2.401 ms,
28.61 µs and 3.755 ms). These durations were model parameters, not
validated measurements for each physical revision. For the updated
warm rise, see [1.6.0 infrared receiver refinement](#160-infrared-receiver-refinement-development).

Recorded integration results on the infrared revision:

- 3,072/3,072 RP-mask observations matched SameBoy 1.0.2 (all 256 write
  values at both speeds across all six revisions).
- 3,396/3,420 total observations matched; the 24 differences are
  intentional sustained-light fade differences. The older SameBoy
  model caps its charge below its fade threshold; GoodBoy allows
  fading and recovery. No physical-hardware precision is implied.
- The guest IR probe completed in all six revisions, with matching
  warmed-rise polls (3 at normal speed and 5 at double speed) and
  GoodBoy fade after 262 and 525 polls respectively.
- 60,000 randomized lazy/scalar comparisons and eight exact edge/
  long-gap checks passed. Receiver state is not advanced per clock
  unnecessarily, and the DMG scheduler receives no IR polling.
- Native SDL3 Release build and the model/compatibility parsing and
  reset checks passed. This is not a physical infrared accessory test.

### Dear ImGui frontend integration

The frontend revision was compared against the immediately preceding
reconnect-enabled source tree using the complete available 28,791-case
differential manifest. It includes all ten physical DMG/CGB revisions,
native and compatibility modes, source-rebuilt GBMicrotest and the
attached AGE, SameSuite and Mooneye additions.

| Test scope | Matched / executed |
| --- | ---: |
| Gambatte hardware tests | 23,058 / 23,058 |
| Source-rebuilt GBMicrotest | 1,026 / 1,026 |
| Mooneye (all selections) | 2,243 / 2,243 |
| SameSuite (including source rebuild) | 1,064 / 1,064 |
| Blargg | 438 / 438 |
| Mealybug Tearoom | 280 / 280 |
| AGE (including source rebuild) | 508 / 508 |
| Other suites and image/cartridge/RTC tests | 174 / 174 |
| **Total** | **28,791 / 28,791** |
| Additional interactive RTC3test pages (DMG-B/CGB-C) | 6 / 6 |
| BGB reconnect/listen/latency lifecycle cases | 23 / 23 |

The differential runner uses the production scheduler and peripherals,
matched dot budgets or terminal PCs, and compares CPU/domain state,
memory, video frames, native PCM and console output. This proves no
observed regression against the previous revision, not that every
hardware-reference assertion passes. The previously documented
revision-specific differences and raw reference results remain unchanged.

GCC Release builds succeeded on Linux with SDL3 3.4.0 and 3.2.10.
CMake performed the actual pinned ImGui download/verification for the
3.4.0 build. The 3.2.10 build used a locally populated copy of that same
release. SDL dummy audio/video and the SDL software renderer were used
for deterministic frontend tests. The native SDL Zenity dialog
integration was exercised using a controlled subprocess, not a visible
desktop picker. Windows/MSVC and macOS were not exercised in this run.

The frontend test exercised empty startup, ROM selection, texture
upload, F5 pause/resume, F8 power cycle, invalid-file rejection without
stopping the current game, a switch from DMG to native CGB, reset into
CGB compatibility, RTC cartridge close while paused (normal GBR3 file),
reopening a cartridge and listen/cancel/close. Additionally, three
successive DMG/CGB lifetime pairs matched their initial run after 20
guest frames, including native PCM and framebuffer hashes.

Two actual frontend sessions connected over loopback while running
the original double-speed CGB serial diagnostics. Both exchanged
120/120 bytes, reported zero errors, and disconnected intentionally.
A trace-disabled serial reply latency sample was displayed, and a
separate independent wire peer confirmed that cancelling listen
preserved the accepted connection and that latency was unavailable
before a local master reply. No subjective audio quality or physical
controller verification is claimed for this headless test.

## Before submitting a change

1. Keep a known-good baseline and build the candidate with equivalent
   compiler, configuration and instrumentation.
2. Pin test source revisions, toolchains, reference files and ROM hashes;
   keep old binaries and diagnostic variants separate.
3. Reproduce the failure on the baseline. Establish the eligible model,
   intended oracle and intended terminal condition before modifying code.
4. For timing changes, trace the relevant hardware edges and gates. Use
   the existing shared primitives in [clock_phase.h](src/clock_phase.h).
   A scheduler phase is an observation point within a T-clock, not an
   additional clock. Keep total clock accounting, event ordering, latch
   lifetimes and gate polarity consistent.
5. Run the affected suite, then the full eligible matrix against the same
   emulated clock budgets. Compare registers, flags, memory, framebuffer,
   audio and serial results, not just aggregate pass counts.
6. Build both native render backends (always included) and exercise the
   default SDL_GPU and forced `--sdl-renderer` paths. Run targeted
   integration tests whenever RTC, serial, audio, pacing, persistence,
   debugger or frontend behavior is affected. For a release, run the
   full pinned local audit and the isolated release-infrastructure gate;
   verify the final packages on the intended platforms.
7. Record newly passing tests and any lost pass, output change, new timeout
   or crash. Do not knowingly accept an unexplained regression. If a
   previously accepted result is shown to be wrong for DMG-B or a
   particular CGB revision, document independent evidence and changed
   oracles separately.
8. For CGB changes, test affected revisions with both native and
   compatibility-mode ROMs as applicable, both CPU speeds, and transitions
   between them. Preserve the established DMG suite and compare actual
   outputs, not just aggregate scores.

Use a physical DMG-CPU B or the corresponding CGB revision where
possible. For DMG, also consult
[the reverse-engineered DMG schematics](https://github.com/msinger/dmg-schematics)
and the gate-level model. Another emulator is useful for differential
testing, but is not the final authority; in particular, avoid per-test
workarounds or model-specific conditions that cannot be justified by the
hardware being emulated.

A useful regression report includes:

- GoodBoy commit, dirty changes and build configuration.
- Hardware target, suite revision, ROM SHA-256, reference SHA-256 and
  toolchain versions.
- Initial state/boot policy, inputs, emulated clock budget, terminal
  condition, actual and expected values, and outcome classification.
- Baseline/candidate differences, debug logs or relevant timing traces.
- Explicit exclusions, manual observations and remaining uncertainties.

A correct failure is preferable to an incorrect pass.

## 27 December 2026: initial supplied v7 SameSuite / Wilbertpol cross-check

Historical binary-specific cross-check; the current release matrix
above supersedes its earlier outcomes. The supplied SameSuite source archive SHA-256
is exactly the one recorded in this document (commit
`f15645fb049a47ea235f6d2c9a033e72d8087901`). The v7 ROM binaries
and modern RGBDS builds are not necessarily timing-identical:
the former encode several source `LD [rDIV], A` and early-channel
envelope writes as `LDH`. RGBDS removed the implicit LD-to-LDH
conversion in 0.8.0. The explicit encodings differ by one M-cycle.

A diagnostic re-encoding of the nine v7 test bodies (same expected
byte tables and harness; relocated internal code targets) established
that this difference reverses the results of both the early extra-length
and late square-DIV tests. On CGB-D/E, removing the two-dot DIV delay
matches all 496/496 SameBoy readbacks with either encoding on each model:
the short form agrees with the embedded expected tables, while the
long form agrees with SameBoy but disagrees with 36 expected bytes.
Do not count the long-form diagnostic as an independent suite pass.

The production correction retains the early-CGB NRx4 extra-clock
phase projection for disabled, non-triggering writes across channels
1/2/3/4, and at that stage retained the two-dot ordinary DIV write deferral on
CGB-0 through C only (subsequently removed as recorded above). The D/E normal-speed compatibility-mode STAT.2
read driver retains the outgoing sampled coincidence at the relevant
line transition without moving the comparator or IRQ timeline.
The four previously discrepant Wilbertpol CGB-labelled LY/LYC tests
now pass each of D/E. The six CGB-C results remain identical to
Gambatte; do not force the late-model readout on the earlier models.

The v7 standalone Blargg OAM timing defect remains separately covered
by the passing combined ROM.

The supplied Linux RGBDS v1.0.4 executables then built all 78
SameSuite ROMs from the original source and from a test-source patch
making the timing-critical LDH writes in nine ROMs explicit.
Exactly nine ROMs changed between the two builds. The original source
build reproduced the previous 70-ROM APU scores (46/63/46/42/63/63)
at that earlier baseline.
The three GoodBoy timing changes yield 21 raw losses on the unmodified
build, and the same 21 raw gains on the explicit-LDH build compared
with the preceding emulator. All 21 changes arise from the nine
identified test bodies; no other verdict, endpoint or fingerprint
changes on the original source-built selection. The two late models
match SameBoy on all 496/496 bytes with each encoding, while the
original and explicit forms respectively match 460/496 and 496/496
of the unchanged embedded expected bytes. Treat these build-specific
raw results separately. The explicit-LDH source correction makes
the emitted timing unambiguous; it does not edit the expected values.

At this earlier stage a freshly rebuilt headless candidate scored
1302/1404 passes versus 1290 baseline. The 95 short-budget timeouts
subsequently completed successfully; see the current matrix for the
separate raw and provisional D/E selections. The expanded GPU and APU
cross-checks, 1321 image configurations, 875 audio configurations,
and 1366 distinct targeted numeric configurations found no new applicable
regression. The CGB D/E runs of three DMG-labelled GPU ROMs now fail
as expected for the wrong model, with the exact SameBoy readbacks;
the corresponding DMG runs remain unchanged.


### Offline cheat audit

The optional local audit add-on exposes `--cheats` in the existing local
runner. Its synthetic ROM probes cover code decoding and comparison, mapped
and explicit RAM bank freezes, RTC register isolation, unclocked writes,
state and rewind behavior, sidecar validation and persistence, reset policy,
and mutual exclusion with link devices. Run the existing full regression
with cheats disabled as well.

### Game Boy Pocket (MGB) — 1.5.0 development

MGB is selected explicitly via `-model mgb` or the hardware menu. The
local `--mgb` audit add-on uses the existing portable headless compiler
and private run directories. It does not modify the original pinned
DMG/CGB manifest or require any boot firmware. Its separate
`mgb-reference.json` pins 66 Mooneye v7 acceptance ROMs: the MGB
register test, shared later-DMG/MGB divider, hardware I/O and serial
startup checks, and generic/GS CPU, interrupts, DMA, PPU and timer
checks applicable to MGB. Model-specific tests for other machines
are not silently reclassified.

The synthetic pair checks all 256 checksum-dependent flag cases,
distinct A identities, auto/explicit selection, CGB-only register
and Mobile Adapter exclusion, normalized MGB/DMG-B hardware state
at startup and after 60 frames with an MBC3 RTC, battery persistence,
both RTC save-state/rewind policies, mixed-model archive slots and
cross-model rejection, and both serial shift directions. The frontend
probe resets from automatic native CGB to MGB and back to DMG-B. Five
local BGB cable pairs exchange actual bytes (MGB/DMG and MGB/native
CGB-C at normal serial speed in both clock roles, plus MGB/MGB) and
verify that offline state tools remain blocked.

Fresh Linux headless validation: 66/66 MGB Mooneye reference cases
passed; the synthetic MGB/DMG comparison, frontend and cable probes
passed. The existing pinned 1,992-case fixture set passed with
1,988 ordinary passes, the same four expected GBMicrotest failures
and zero unexpected outcomes. All 28,009 historical pinned ROM/model
endpoint fingerprints also match the accepted reference exactly.
Six MBC3/HuC3/TAMA5 RTC/guest-state comparisons (offline and Mobile
Adapter attached) match the previous snapshot, and the existing BGB,
infrared, printer, SGB/SGB2 controller, Mobile Adapter EEPROM/packet/mail
trace and cheat probes pass. Separately instrumented quiet-window
probes match the previous build in 18 DMG-B, CGB-C and SGB2 runs and
match DMG-B in six new MGB runs (identical quiet counts, serialized
hardware, audio and video fingerprints after the guest clears A).

Native Windows desktop validation, physical LCD/analog characteristics
and separately evidenced MGB-specific timing differences remain
outside these headless checks. The Game Boy Light has not been added
as a hardware model.

### Original Super Game Boy (SGB1) — 1.5.0 development

Select SGB1 explicitly in the hardware menu or use `-model sgb1`. The
`sgb` alias continues to select SGB2. The original NTSC oscillator is
represented at 4,295,454 Hz (61.1679 GB frames/s); the 70,224-dot guest
frame, scheduler and quiet certificates are unchanged. SGB1 and SGB2
have separate model-tagged state payloads.

Install the optional local SGB1 add-on beside the existing audit
runner and run `python integrate_sgb1.py`, then use `--sgb1` in the
existing audit command with the other feature flags retained. For a
targeted run use `python sgb1_audit.py --source <source> --v7 <v7-root>
--out <new-output>`. The original add-on provides 66 SHA-256-pinned Mooneye v7
cases and synthetic tests of entry registers, exact host frame and
fast-forward pacing, recovery limits, audio source rate, RTC boundaries
(MBC3, TAMA5, HuC3), fractional state restoration, live-RTC and
restore-RTC rewind, state model rejection, SGB command/transfers,
controllers/extended inputs and frontend link exclusion.

The real SGB1 cartridge has no external serial link socket. Test that
BGB and printer attachment are refused only in SGB1, that a pre-opened
listener is closed on SGB1 load, and that SGB2 can attach again after
reset. Guest serial console remains available offline. Native CGB
Mobile Adapter and existing IR rules are not changed.

Original SGB1 implementation, Linux headless validation: 65/66 SGB1 Mooneye v7 cases pass,
including `boot_regs-sgb`, `boot_hwio-S` and `boot_div-S`. The
alternative `boot_div2-S` does not match the fixed divider handoff and
was reported as a known non-match, not hidden (resolved in the
SGB startup timing correction below). Exact SNES startup
handshake/raster timing and PAL are outside this firmware-free projection.
Existing 1,992-case CI selection reports 1,988 passes and the same four
known GBMicrotest failures (zero unexpected); 28,009 pinned endpoints
match the previously accepted baseline. Instrumented real-core checks
match all 24 prior DMG-B, native CGB-C, SGB2 and MGB runs in quiet counts,
serialized guest state, PCM and video hashes; six new SGB1 runs retain
quiet operation, and three paired guest-state/PCM/video comparisons
match with debug windows open and closed. Prior printer, infrared,
SGB2, extended-controller, Mobile Adapter EEPROM/packet/mail and
Game Genie/GameShark probes pass. The previous MGB audit also passes
66/66 references, both state/model checks and all five BGB cable pairs;
the separate BGB pause/resume and device-exclusion probe passes.
Native Windows builds, GUI behavior
and physical audio output still require the maintainer's validation.

### 1.5.0 development — Camera album export

The Camera export patch is based on the SGB1 snapshot accepted on Windows.
It changes host album reading/export and the explicit worker copy only;
the guest scheduling, RTC, capture, serial/link and state archive schemas
are unchanged.

GCC headless audit against the patched sources:
- Full pinned fixture suite: 1,992 cases, 1,988 passed, four established
  GBMicrotest expected failures, no unexpected or XPASS results.
- Pinned endpoint comparison: 28,009/28,009 exact outputs.
- 30 instrumented quiet-path comparison cases, across DMG-B, native CGB-C,
  SGB2, MGB and SGB1, with diagnostics toggles and passive trace settings:
  exact counts and state/PCM/LCD/diagnostic hashes versus the accepted SGB1
  tree. No quiet-path optimization was changed.
- MGB: 66/66 hardware reference cases, synthetic core/frontend and five
  BGB transfers. SGB1: 65/66 references, the existing documented
  `boot_div2-S` startup DIV phase discrepancy, all synthetic checks passed.
  Existing SGB2 and extended controller, Camera capture (DMG, compatibility,
  native CGB and double speed), printer, infrared, Mobile Adapter EEPROM,
  mail and packet, Game Genie/GameShark checks passed. Synthetic real-peer
  BGB 1.4 connection before ROM load, bidirectional pause, Preferences,
  device exclusion and printer after disconnect passed.
- New synthetic Camera album cases verify ordered slot selection,
  independent checksums, blank/corrupt/truncated inputs, final slot reads,
  exact grayscale pixels and contact-sheet layout (PNG CRC, zlib and
  pixel validation implemented independently in Python), non-overwriting
  names, unchanged battery bytes, active capture/state invariance, worker
  pause/state identity, printer exclusion, rewind/fast-forward exclusion
  and state-load/rewind/reset invalidation.

The host album UI compiled in syntax checks with the existing SDL/ImGui
headless declarations. The maintainer subsequently confirmed native
Windows regression success. A visual smoke test with a real Camera/Pocket
Camera save remains separate.
The add-on integrates as `--camera-album` in the local audit kit; it
uses exclusively synthetic cartridge and SRAM data, not the user's save.


### 1.5.0 development — SGB1/SGB2 startup timing correction

Based on the Windows-accepted Camera album export snapshot. The
original SGB1 fixed divider seed passed `boot_div-S` but not
`boot_div2-S`; SGB2 incorrectly inherited ordinary DMG DIV, JOYP
and startup audio state. The startup packet bit counts and checksums
produce eight possible aligned divider phases ($D842–$D85E). Both
SGB revisions now use that firmware-free projection and shared
SGB JOYP/NR52 initialization. No BIOS is required or included.

Install the updated SGB local audit add-on over the previous one.
The existing `--sgb1` option now validates both models: 66 pinned
Mooneye v7 cases per model, with the appropriate startup-register
fixture for each. Both divider variants and `boot_hwio-S` must pass
for both models; no SGB divider mismatch is waived. Synthetic startup
tests exercise all eight phases under both models, variations beyond
the header boundary, startup I/O/CPU IDs, model clock rates and
evolved divider restoration. Existing SGB1 RTC, link gate, command,
extended input, save/rewind and frontend probes still run.

The cold-start SGB state (and hence some early audio/timing hashes)
changes deliberately. Existing state archives keep their stored phase:
the seed is calculated only on reset. DMG, MGB, CGB, RTC conversion,
frame lengths, quiet scheduling and link timing/port policy are
unchanged. This is a startup projection, not full SNES-side, PAL or
cycle-exact SGB boot emulation.

GCC headless validation against the corrected sources:
- SGB1: 66/66 passed (previously 65/66); SGB2: 66/66 passed
  (previously 63/66). All 132 references are required passes.
  All synthetic SGB probes passed, including 32 cartridge-entry cases.
- Standard 1,992-case CI selection: 1,988 passes, four unchanged
  expected GBMicrotest failures, zero unexpected results or XPASS.
  All 28,009 pinned endpoints match exactly.
- Instrumented quiet path: 18 exact cold-start DMG-B/CGB-C/MGB
  comparisons; 12 exact SGB1/SGB2 comparisons after restoring accepted
  baseline guest payloads (counts, state, PCM, LCD and diagnostic
  hashes). Six additional corrected-SGB pairs with diagnostics toggled
  have identical guest, PCM and LCD hashes and retain quiet intervals.
- MGB 66/66 and its five BGB transfers; Camera capture/album/PNG,
  SGB commands/extended controllers, printer, infrared, Mobile Adapter
  EEPROM/mail/packet, Game Genie/GameShark and BGB peer lifecycle probes
  passed.

Native Windows regression and both WHICHBOOT SGB/SGB2 identity and
startup timing checks were subsequently reported passing by the maintainer.
Physical SGB hardware validation is not claimed.

## 1.5.0 debugger workflow

The synthetic local `--debugger-workflow` add-on exercises symbol parsing
(BOM/CRLF, comments, aliases, ambiguity, invalid and oversized inputs),
bank-specific breakpoint matching and exact removal, watchpoint ordering
and cross-page navigation/removal, normal and CB instruction bytes, MBC1
bank switches, HALT idle exclusion, the 65,536-row cap, exclusive trace
exports and byte-for-byte guest-state equivalence with tracing on/off.
Worker probes cover stale generation rejection, capture lifetime,
paused stepping, frame advance, reset, state restoration, and printer
attachment exclusion. No commercial ROMs or symbol files are required.

Linux/GCC headless validation against the Windows-accepted SGB timing
baseline: 1,992 standard cases with zero unexpected results, all 28,009
pinned endpoints exact, and all 30 instrumented cases exact in a
three-way comparison (accepted baseline, new code trace disabled, new
code trace enabled). The instrumented cases cover DMG-B, native CGB-C,
MGB, SGB1 and SGB2, comparing quiet scheduler counts, serialized guest
state, PCM, LCD and diagnostic hashes. SGB1/SGB2 132/132 and MGB 66/66
reference tests, five MGB BGB transfers, Camera album/capture, printer,
infrared, Mobile Adapter profile/packet/mail and cheat probes passed.
Both ImGui viewer headers passed a headless C++ syntax check. Native
Windows regression acceptance of the debugger patch was subsequently
reported passing by the maintainer.


## 1.5.0 Mobile Adapter interoperability

The optional local `--mobile-interop` audit uses the standard harness
directory and private TCP/UDP loopback fixtures, without new ROMs or
reference data. It covers endpoint parsing, resolver cancellation,
IPv4 hostname-based redirect with forced port, explicit direct guest DNS
and TCP/UDP, NUL-terminated DNS names, invalid destination/error
recovery, EEPROM retention and serial rebind with live sockets.
The latter verifies that physically attached serial reinitialization
closes sockets and restarts the protocol, then another Nintendo
handshake completes without falling through to the console. Deliberate
detached serial writes generate exactly one payload-free trace marker.
BGB hostname/IPv6 connections exchange an actual clocked serial byte;
IR hostname/IPv6 connections reproduce the existing timestamped optical
edges. IPv6 loopback is skipped only if the host cannot bind it.

Linux/GCC headless verification against the Windows-accepted debugger
snapshot: 1,992 standard fixture cases (1,988 passes, four known
failures, zero unexpected and zero XPASS); all 28,009 pinned endpoints
exact; 30 three-way quiet-path cases exact (state, guest, PCM, LCD,
scheduler/diagnostics counters with instruction trace off/on). Existing
Mobile Adapter profile, packet and mail trace checks, all three Mobile
Adapter RTC hardware-state comparisons (MBC3, HuC3 and TAMA5), printer
and IR RTC comparisons, SGB/SGB2, MGB, Camera and cheat/debugger audits
passed. The main desktop translation unit also passed a C++ syntax check
with existing SDL/ImGui stubs. All nine new synthetic groups passed, including hostname
fallback to IPv6-only listeners. No fixture or save-state format changed.

The maintainer subsequently confirmed the Windows regression and full
local audit passed. The real Mobile Trainer REON test via `localhost`
completed normally, as documented in the 1.5.0 release matrix above.
The earlier reported console signature was clarified as output from
before a reset, and no new occurrence was observed in the final test.
The new metadata trace still distinguishes attached console fallback
from output following a traced detach; it does not establish the cause
of any prior independent incident.

## 1.6.0 TPP1 cartridge controller (development)

The optional `--tpp1` local audit compiles
`harness/tpp1_probe.cpp` with the same production translation units as
the existing kit. The standalone `tpp1_audit.py` runner is also supported.
It generates every ROM inside the chosen audit output directory; no
new or rewritten pinned reference files are necessary.

- Extended header validation, full bank-latch readback, mirrors, bank
  zero, the highest available bank, undriven banks, ROM-write isolation,
  all 256 SRAM banks, read-only SRAM and debugger access. A 16 MiB image
  and 2 MiB SRAM exercise storage beyond the legacy mapper buffers.
- Optional SRAM battery, RTC and single/multiple-speed rumble flags;
  reopen resets mapping, and only the declared nonvolatile data is saved.
- RTC second/minute/hour/day/week rollover, sticky wrap flag, latch
  isolation, set/stop/start, partial divider preservation, offline
  catch-up, corrupted RTC protection and SGB1 oscillator conversion.
- Native CGB state save/load with and without live-RTC restore, both
  rewind policies, restore rebind and reopen of a state containing the
  full 2 MiB SRAM. Opening legacy MBC3 after TPP1 preserves the original
  RTC disk format and register behavior.
- Shared RTC equivalence: program the same time and halt/divider phase
  using both MBC3 and TPP1 mapper commands. Compare the complete
  `rtc_state()` payload and all non-wall-timestamp bytes in the original
  31-byte GBR record. Verify TPP1 days above 511 survive reopen and
  subsequently advance using the existing RTC. The unaccepted 32-byte
  development-only record is rejected without being overwritten.
- Two runs of an identical 120-frame native CGB TPP1 RTC guest, offline
  and with the Mobile Adapter attached, compare serialized hardware
  byte-for-byte; attached save-state and rewind restrictions still apply.
- Optional standalone `--max-rom` tests loading all 65,536 ROM banks and
  selecting FFFF. It needs a 64-bit host with sufficient memory and disk
  space; it is deliberately not part of the default regression command.

Linux/GCC headless verification: all nine default TPP1 process runs and
the optional 1 GiB test passed, including an exact offline/attached state
comparison. The 1,992 standard fixture cases matched 1.5.0 exactly
(1,988 passes, four known failures, zero unexpected and zero XPASS).
All 28,009 pinned endpoints and 30 three-way quiet-path cases matched
exactly. The original, refreshed Mobile Adapter audit (including MBC3,
HuC3 and TAMA5 offline/attached state comparisons), Mobile Adapter
interoperability / BGB / IR, MMM01 and MBC6 audits passed.
The maintainer subsequently verified the full Windows regression suite.
Source inspection additionally confirms that `rtc_advance_clocks_at()`,
`rtc_apply_offline_elapsed()`, `rtc_halted()`,
`rtc_sync_realtime_at()`, `rtc_pacing_complete()`, `rtc_latch()`,
`rtc_v3_size()`, `rtc_save()`, `rtc_state()` and `rtc_state_reanchor()`
are identical to 1.5.0. Only the day-counter capacity, register-mask
validation and common register-access helpers are needed by TPP1's
mapper-side encoding. No private TPP1 RTC storage exists.
Physical rumble characteristics, TPP1 flash programming, undefined
commands and sub-3-microsecond latch access behavior are not certified.


## 1.6.0 deterministic input movies (development)

The optional local audit add-on supplies `harness/input_movie_probe.cpp`
and `input_movie_audit.py`. Use the latter standalone with a new output
directory, or call it once with `--integrate` to append
`--input-movie` to the existing full local runner. No existing harness
or pinned reference is replaced.

- Synthetic DMG-B, MGB, native double-speed CGB-C, SGB1 and SGB2 guests
  record 140 boundaries; two replays compare their exact recorded
  oscillator count, serialized final guest state, PCM buffer, LCD pixel
  and color hashes per frame, and the same EOF behavior.
- Ordered same-boundary button press/release, held input before
  recording, SGB player-two input, live physical input suppression,
  pause/resume, and input resynchronization after playback are checked.
- MBC3, HuC3, TAMA5 and TPP1 (DMG, SGB1, native CGB) replay the shared
  RTC and its fractional phase. The original guest is restored at Stop
  and normal shutdown; persisted SRAM and all GBR clock/phase bytes
  other than the normal wall timestamp are preserved.
- Reject incompatible identities and configurations, truncated or
  corrupt files, impossible timestamps even with a valid file checksum,
  occupied output paths, cheats, link attachment and non-deterministic
  controls. A deliberately incorrect final hash must pause with a
  mismatch and leave the original guest recoverable.
- The frontend-worker probe records from a paused guest, checks the
  pause RTC preference/command ordering, rejects conflicting actions,
  verifies automatic EOF pause and original-session restoration, then
  uses ordinary save states and rewind again.

Linux/GCC: full 1,992-case release reference suite (1,988 passes, four
unchanged known failures, zero unexpected and zero XPASS), all 28,009
pinned endpoints and all 30 exact quiet-count/state/PCM/LCD/debug
comparisons passed against the accepted TPP1 snapshot. The nine TPP1
checks, original 12-process Mobile Adapter audit (including MBC3/HuC3/
TAMA5 offline/attached comparisons), Mobile interoperability / BGB /
IR loopback checks and both debugger workflow groups also passed.
The main UI was syntax-checked against the local SDL3/ImGui stubs.
The maintainer subsequently confirmed the Windows build and full
regression suite. The movie patch does not change `rtc.cpp`, `rtc.h`,
`core_account_clocks()`, the scheduler dispatch or guest save-state
schema.


## 1.6.0 Camera exposure refinement (development)

[Pan Docs' Camera timing notes](https://gbdev.io/pandocs/Gameboy_Camera.html#game-boy-camera-timings)
document that CGB double speed doubles PHI and halves the exposure time
for the same register value. The existing capture duration, measured in
CPU clocks, remains `4 * (32446 + (N ? 0 : 512) + 16 * exposure)`.
The simulated optical response now uses a nominal exposure of 0x0600
rather than 0x0300 when the capture begins in native CGB double speed.
The existing latch of image and capture parameters is preserved, including
suspend/resume and state restore. This is a relative exposure correction,
not physical sensor calibration or a simulation of mid-exposure speed
changes.

The existing local `--camera` option (and standalone `camera_audit.py`)
now runs the added cases as part of `harness/camera.cpp` in DMG-B,
CGB-C compatibility, native normal speed and native double speed. No new
flag, integration script, ROM, reference or state schema is required.
Each case checks the full 128x112 converted image at two exposure settings,
a dark and a bright uniform input, and zero exposure with a spatially
varying input and inversion. The busy flag must clear on the same precise
CPU edge as before. Existing banking, RAM gating, progressive capture,
suspend/resume, in-flight state restoration and SRAM checks remain.
The updated harness fails against the previously accepted uncorrected
double-speed implementation and passes with the correction.

Linux/GCC: all four Camera modes passed; the standard 1,992-case fixture
suite had 1,988 passes, four unchanged known failures, zero unexpected
results and zero XPASS. The full existing local runner, with all 18
feature options including `--camera`, passed all probes and matched all
28,009 pinned endpoints (4,547 verified ROM hashes). Independent
`--rescore` scoring was not repeated. All 30 quiet-interval three-way
comparisons matched the Windows-accepted input movie snapshot. The refreshed original
Mobile Adapter audit passed, including exact MBC3/HuC3/TAMA5 offline/attached
state comparisons. No RTC, clock scheduler, serial, rewind, state schema,
or non-Camera guest behavior code was changed. The maintainer subsequently verified the full Windows regression suite.
Real camera calibration remains pending.


## 1.6.0 HuC3 programmable tone (development)

The [GBKiss pattern investigation](https://gbkiss.org/tech/alarm#pattern)
identifies a partial, hypothesized programmable tone format. GoodBoy
accepts bounded, explicitly terminated streams beginning with the observed
40/Cx-or-Fx/Ax header, note commands 0x–7x, rest commands 80–87,
transposition Ax and end B0. Byte assembly uses the existing MCU's
nibble-addressed memory, including odd pointers; it never wraps a truncated
stream into unrelated registers. No ROM tone data is built in. Other
headers, unknown commands, missing terminators and truncated patterns
retain the existing generic 600 ms custom-alert fallback. The extended
calendar alarm rules in the [physical research](https://gbdev.gg8.se/forums/viewtopic.php?id=744&p=2)
are still incomplete, so the existing decision not to fire unknown extended
records is preserved.

The pitch anchor is A7 + 1 = C4; equal-tempered pitch, note lengths and a
nominal 300 ms quarter note approximate the proposed encoding. The source
lists tentatively identified tempo commands but no verified mapping, so the
tempo argument does not change the nominal duration. Exact pitches,
firmware timing, waveform, envelopes, rests and unknown commands need
further physical verification. Built-in alert approximations are unchanged.
The decoded duration is applied at the existing `fire_alarm()` entry for
both automatic alarms and double-6E preview; the same MCU deadline and
existing cartridge master ticks defer commands. The native APU and its
PCM are not changed. The speaker history snapshots a bounded pattern at
trigger time so later MCU writes do not alter previously generated audio.
Offline delivery retains alarm state and the header without synthesizing
or replaying old audio. No RTC divider, calendar, scheduler, alarm scan,
repeat policy, serial, link or GBR persistence implementation is changed.

Save-state/rewind archives retain the existing HuC3 field layout for all
inactive, built-in and old generic-alert states. A newly decoded sounding
tone uses the impossible active-start value UINT64_MAX as a marker for a
checked extension containing its actual start and bounded latched stream.
The decoder reconstructs the duration at validation/load and verifies that
it equals the existing tone deadline. Older generic custom alerts remain
generic after load. Older builds cannot load states with the new active
pattern extension. No extension is written to GBR battery files. Movies
that include newly decoded custom alarms may require rerecording because
the guest-visible busy duration and final state can differ.

The local audit adds `--huc3-tone` through `huc3_tone_audit.py --integrate`,
using `harness/huc3_tone_probe.cpp`. It can also run standalone. Seven
synthetic fixtures cover DMG-B, MGB, CGB-C compatibility, native normal
and double speed, SGB1 and SGB2. They check separate notes/rests at 48 kHz
and 32768 Hz, exact end/deferred-command deadlines, the HuC3 header and
last-alarm readout, odd pointers and end-of-RAM bounds, unchanged generic
and built-in fallback, malformed extension validation, disk state restore,
rewind with both RTC policies, the ordinary repeating alarm dispatched
through real guest clocks, offline alarm delivery without audio, and the
original battery record size. All seven passed in Linux/GCC. The new
harness fails on the Windows-accepted Camera baseline at the old fixed
custom alert duration. No proprietary ROMs or tone sequences are included.

The full Linux/GCC main local run passed with all 19 feature options and
all 28,009 endpoints matching the pinned references and the accepted
Camera snapshot (4,547 ROM hashes verified). All 1,992 standard fixture
cases matched (1,988 passes, four unchanged known failures, no unexpected
results or XPASS), and 30 quiet-interval three-way comparisons matched
exactly. The original 12-process Mobile Adapter probe, including exact
MBC3/HuC3/TAMA5 offline/attached state comparisons, also passed. Cross-build
checks restored a previously saved generic custom preview without altering
its duration and verified that the old build rejected a new active custom
snapshot without modifying its guest state. No independent `--rescore`
scoring was repeated. Native Windows and real HuC3 cartridge verification
of the new pattern interpretation remain pending.


## 1.6.0 infrared receiver refinement (development)

Nintendo's [Game Boy Programming Manual, sections 2.6.3.3–2.6.3.4, p. 38](https://files.nekoblog.org/uploads/pdf/39999184-GameBoy-Programming-Manual.pdf#page=38)
describes double-speed transmission pulses of about 25 microseconds
(approximately 210 master periods), and recommends a 50 ms receiver
settling interval before communication. The previous fully warmed
240-period threshold exceeded that pulse width. A valid short pulse
could therefore pass without RP bit 1 ever becoming low.

The nominal warmed rise is now 160 master periods (about 19.07 µs),
leaving about 50 periods for guest polling of a 25 µs pulse. This is
a compatibility-oriented engineering choice, not a measured physical
threshold for all CGB revisions. The cold detection threshold (20,140),
sustained-light detection window (31,500), saturation ceiling (52,148),
and RP gating/read masks are unchanged; the idle equilibrium increases
by 80 periods. The manual's requested settling time is a programming
recommendation, not an exact measured cold detection threshold, so
the existing cold-rise model is retained. We do not model ambient
lighting, strength, distance-dependent fade, phototransistor noise, or
the reported ambiguous RP enable/disable behavior without better
physical measurements.

Only `src/cgb_infrared.h` changes in the production core. The lazy
settlement still uses the shared native CGB master time and the same
13 serialized bytes (cursor, charge, external light); no new clock,
per-tick polling, state version, event queue, RTC or link timing
path exists. Incoming network edges are still applied at their original
guest timestamps with the same propagation delay. HuC1/HuC3 digital
cartridge IR, serial links, the Mobile Adapter, and offline RTC policies
are unchanged. A saved receiver restores its original charge and
timestamp using the refined thresholds, without archive conversion.

The existing local `run.py --infrared` now executes twenty groups
(thirty process runs), preserving the original eight groups. Twelve
new native receiver groups cover all CGB revisions at both speeds,
using the production clock dispatcher and RP bus. Tests cover cold
threshold, fade, dark recovery, 158/160/208/210/216 master-period
pulses, local LED feedback, enable-mask behavior, disk state and
rewind midway through a pulse. All five original timestamped network
pairs also exercise a 210-period valid pulse and a 158-period pulse
below the new nominal threshold. The original guest-ROM frontend
pause/exclusion and MBC3/HuC3 offline/linked hardware-state comparisons
are retained. The existing Mobile Adapter interoperability harness also
checks the revised exact IR detection boundary for its hostname and IPv6
peer cases; no Mobile Adapter or BGB behavior changes. The new short-pulse
check fails on the Windows-accepted
HuC3 baseline before applying the refinement.

The audit is headless and uses synthetic cartridges. Actual IR range,
ambient behavior, exact phototransistor response and end-to-end live
game exchanges with this revision remain to be verified.

## 1.6.0 early-CGB cross-domain APU timing study

Baseline: the maintainer's Windows-validated 1.6.0-development infrared
receiver snapshot, including the complete shared RTC, deterministic
input movie, HuC3 tone and Mobile Adapter work. This investigation changes
only documentation and the optional local audit. No emulator timing,
model selection, startup registers, ROM contents, shared scheduler,
quiet-boundary certificates, state schema, RTC or link behavior is changed.

The local SameSuite v7 input set contains 70 APU ROMs. The result-table
addresses and expected arrays were extracted from the corresponding
supplied SameSuite source (including symbol addresses where appropriate),
then checked against the unchanged ROM bytes. Each test is run to its
register completion signature with a 32,000,000-dot upper bound, not a
fixed partial-frame observation. The audit retains both the actual
accepted-snapshot bytes and the original embedded expected bytes.

| Model | Raw | Explicit suffix filter | Exact accepted readbacks and terminal dots |
| --- | ---: | ---: | ---: |
| CGB-0 | 43/70 | 43/67 | 70/70 |
| CGB-A | 63/70 | 59/63 | 70/70 |
| CGB-B | 43/70 | 43/67 | 70/70 |
| CGB-C | 39/70 | 39/63 | 70/70 |
| CGB-D | 63/70 | 63/63 | 70/70 |
| CGB-E | 63/70 | 63/63 | 70/70 |

The suffix selection is unchanged from the earlier table (including the
explicit 0/B and 0/B/C selectors, rather than attributing those references
to A). The 76 remaining eligible failures all occur on CH1/CH2 on
0/A/B/C; the earlier same-model SameBoy comparison reproduced 60 of their
arrays exactly. Neither that agreement nor the raw passes is independent
physical evidence. The supplied SameSuite APU README specifically cautions
that PCM reads on C and earlier can glitch in the M-cycle of a change and
that NRx2 envelope writes were characterized on E, not all early parts.
The relevant frequency-change tests separate the immediate PCM sample from
a later sample. In particular A and 0/B/C have distinct expected pairs.

### Cross-domain hypotheses

We built private research variants on the accepted source, with the
existing scheduler and bus-event plans, not changes to oscillator rates
or separate APU/RTC clocks. The unmodified research binary reproduced
all 420 cases including state/PCM/LCD endpoint fingerprints. Each
counterfactual below covers the 36 CH1/CH2 ROMs on 0/A/B/C (144 cases).
Changes are relative to the accepted raw results. "Endpoint" includes
the terminal time and the existing state/audio/video fingerprint; the
result-table columns refer exclusively to guest PCM and status bytes.

| Counterfactual | Changed arrays | Changed endpoints | Raw gains / losses |
| --- | ---: | ---: | ---: |
| PCM12 precharged CPU bus observation from T2 or T3, retaining existing early rise mask (0/B/C) | 0 | 0 | 0 / 0 |
| PCM12 T4 before-tick or after-timer sample, retaining existing mask (0/B/C) | 0 | 0 | 0 / 0 |
| Narrow existing early rise mask from two dots to one, or remove it | 72 | 72 | 63 / 3 |
| Remove mask plus T2 precharge observation | 27 | 27 | 18 / 3 |
| Remove mask plus T3 precharge observation | 72 | 72 | 63 / 3 |
| Extend early rise mask to three dots | 0 | 0 | 0 / 0 |
| NRx4 T3 to T2 | 0 | 0 | 0 / 0 |
| NRx4 T3 to T4 | 108 | 108 | 0 / 42 |
| NRx2 T2 to T3 or T4; low frequency write to T3; DIV T2 to T3 (separately) | 0 | 0 | 0 / 0 |
| Short KEY1 settling interval plus or minus one old-speed T-clock | 0 | 44 | 0 / 0 |
| Old-speed APU DIV reset input aperture 2T to 0T or 4T | 0 | 0 | 0 / 0 |
| Sweep restart release hold 6 to 4 dots | 4 | 4 | 0 / 4 |
| Sweep restart release hold 6 to 8 dots | 0 | 0 | 0 / 0 |
| Local APU control reset phase 0 to 1 or 2 | 106 | 106 | 6 / 40 |
| Local APU control reset phase 0 to 3 | 8 | 8 | 0 / 2 |
| Local APU control reset phase 0 to 4 | 0 | 0 | 0 / 0 |
| Combined local bus shift: NRx4 T2, NRx2 T3, frequency low T3, DIV T3, PCM12 T3 aperture | 0 | 0 | 0 / 0 |
| Combined speed: selector +1T, old-tap input aperture 4T, NRx4 T2, PCM12 T3 aperture | 0 | 44 | 0 / 0 |
| Combined APU reset phase 2, NRx4 T2, PCM12 T3 aperture, DIV T3 | 106 | 106 | 6 / 40 |

The mask-removal raw gains include passes against revision-inapplicable
expectations. All three explicitly 0/B/C-labelled frequency-change
passes are lost in these variants. A shorter sweep hold loses four
passes; moving the selector changes no table but moves endpoint
coordinates across other clock consumers. Large reset-phase or trigger
write shifts damage existing timing rather than resolving the small
remaining PCM differences. These experiments do not establish that
every untested aperture is correct. They do rule out treating these
particular combinations, or the late PCM path by itself, as verified
refinements. No research knobs or altered timing constants are shipped.

Next evidence needed: model-labelled captures of PCM12/34 immediately
before/after rising and falling PWM and envelope transitions in both
speeds, with DIV, TIMA and LY observations that distinguish oscillator
phase from CPU read aperture; NRx2 writes with stopped and running
envelopes; CH1 sweep reloads following DIV and KEY1/STOP. Compare
against the existing measured revision-specific frequency and extra
length cases. Do not select timing constants by generic pass count.

### Local audit and state replay

The optional local flag `--early-cgb-apu` adds
`harness/apu_revision_probe.cpp` and
`harness/cgb_apu_timing_probe.cpp`. Its new pinned
`reference/cgb-apu-readbacks.jsonl.gz` contains 420 rows of input
SHA-256, result-table offset, actual and original expected bytes,
terminal dot coordinate and model applicability. It is an accepted
emulator regression reference, not a replacement hardware oracle.
Old reference files and original checks are unchanged. The driver
writes the actual byte differences to the chosen output's logs; it does
not regenerate references or turn known failures into hardware passes.

A synthetic native-CGB guest repeatedly writes NRx2/NRx4/frequency,
samples PCM12/34, NR52, DIV, TIMA, STAT and LY, resets DIV, and executes
ordinary KEY1/STOP transitions. Progress bytes verify execution at each
speed. Six independent model runs save at a real host-frame boundary
and replay six frames from disk and rewind. Digital state and LCD
match uninterrupted execution exactly. The analog coupling capacitor
charge matches to within 1e-12; state load deliberately resets the host
resampler/PCM queue, so the uninterrupted host audio epoch is not
compared bit-for-bit to a reset epoch. Both restored executions must
match each other byte-for-byte, including the full guest state and PCM
and LCD fingerprints. No state-format or audio-epoch policy change.

An independently rebuilt private scalar test disabled CGB CPU quiet
windows and retained double-speed APU credit, leaving the same CPU,
timer and APU tick functions and raw-sample machinery intact. All 420
SameSuite raw arrays, completion coordinates and full endpoint
fingerprints matched the normal optimized build exactly. All six
synthetic cross-domain replay fingerprints also matched exactly,
including serialized state, PCM and LCD. The scalar build was only a
test instrument, not an additional production scheduler.

The integrator `integrate_early_cgb_apu_audit.py` (equivalently
`early_cgb_apu_audit.py --integrate`) adds the optional flag without
replacing the existing runner, and is idempotent. The standalone
driver takes `--source`, `--v7`, `--out` and `--jobs`.
Use the already pinned v7 ROM tree, a fresh output directory and the
native compiler. No supplied or commercial ROMs are included in the
audit add-on. Native Windows verification of this new harness remains
pending.

Linux/GCC validation passed with all 20 feature flags in the main local
run, verifying all 4,547 pinned ROM hashes and matching all 28,009
existing endpoints. The separate standard 1,992-case regression had
1,988 passes, four unchanged expected failures and no unexpected
results. The original 12-process Mobile Adapter probe passed, including
exact MBC3/HuC3/TAMA5 offline/attached guest-state comparisons. The
new audit independently passed all 420 exact readbacks and six replay
runs and then passed again within the main local run. Independent
`--rescore` was not repeated for this documentation/audit-only change.


### Shared envelope clock / PCM aperture candidate

Do not confuse a revision-specific PWM-rise suppression with a volume
ripple. The generic alignment tests and the explicitly 0/B/C-labelled
frequency-change captures exercise the former. Their outcomes remain
unchanged. The DMG-CPU B netlist is a structural guide, not a CGB die
netlist: HORU samples volume/period terminal state, EG_TICK holds the
complemented period load open, and the BURE edge releases that hold and
can clock the falling-edge volume TFF bank. The first clock and
higher direction-selected ripple clocks are not interchangeable. CGB
adds PCM register observation of the resulting digital levels.

Published SameBoy behavior
(https://github.com/LIJI32/SameBoy/blob/master/Core/apu.c ,
envelope tick observations) is consistent with higher PCM bits lagging
on double-speed envelope transitions, with different immediately
available low bits on CH1, CH2 and CH4. It describes CGB-0 variability
even among individual units, including a reported CH2 1-to-2 case.
This is empirical inspiration from a separate implementation, not
proof that the CGB uses the same physical cell routing. The proposed
T2/T4 aperture and deterministic reported CGB-0 nominal behavior
remain provisional.

The candidate samples the existing EG_TICK/volume pins at the
existing CPU read-window opening and closing edges. Only an observed
shared divider-latch rising edge, running envelope tick closing, no
coincident channel restart, and corresponding volume changing can
retain low bits of the higher ripple stages; final live PCM
still supplies all PWM gating. The existing precharged-bus primitive
resolves the output. No timed event is added to the APU, no independent
clock or counter is introduced, and no new serialized state is needed:
both observations occur within one CPU bus operation. The mixer,
ordinary debug/DMA peeks, normal-speed reads, and old PWM-rise and
length/restart/sweep rules are unchanged. Operand, normal opcode,
CB opcode and HALT-prefetch reads use their existing read windows.
Dedicated opcode/HALT-prefetch collision vectors have not yet been
measured on hardware.

The original generated guest uses period-1 envelopes and natural
divider edges (not an externally assigned APU position). Its four
initial states exercise 1->2, 3->4, 7->8 and 8->7, across four CPU
read alignments, with CH1/CH2 together or CH4 alone. Example candidate
PCM12 byte transitions at the coincident double-speed read:

| Volume transition | Before | Settled | Coincident, nominal B | Coincident, nominal 0 |
| --- | --- | --- | --- | --- |
| 1 to 2 | 11 | 22 | 20 | 00 |
| 3 to 4 | 33 | 44 | 00 | 00 |
| 7 to 8 | 77 | 88 | 00 | 00 |
| 8 to 7 | 88 | 77 | 31 | 31 |

All bytes are hexadecimal. The following read sees the settled value.
CH4 alone produces 00/00/00/10 respectively, with CH3 silent. All
12 normal-speed controls pass on both the accepted and candidate core.
The original core fails all 12 new double-speed candidate tests; the
candidate passes all 24. These are explicitly hypothesis checks, not
new hardware captures. No existing expected arrays have been changed.

The local audit generates the probe ROMs in its chosen output run
directory and reports them separately from the 420 pinned SameSuite
comparisons. The accepted readbacks, raw pass totals and terminal
fingerprints remain exact (420/420). A privately rebuilt scalar
candidate, using the existing scalar comparison instrument, matches
all 420 original arrays/fingerprints and all 24 candidate-vs-optimized
generated guest readbacks exactly. This is a candidate patch for
review, not a claim that the earlier revision-specific failures
have been corrected.

Linux/GCC: full build of the candidate and all twenty feature flags
passed, matching 28,009/28,009 existing endpoints; the standard
1,992-case regression also passed with four unchanged known failures.
After additionally requiring the shared divider-latch transition and
excluding coincident restart, the relinked final candidate passed the
420-table/24-guest/six-replay audit, the 1,992-case regression, and
the original 12-process Mobile Adapter test (exact offline/attached
MBC3, HuC3 and TAMA5 hardware state). Windows and new physical
hardware validation remain pending.

### Shared signal fanout investigation and CPU read-bus candidate

Baseline: the shared envelope / PCM aperture candidate above, subsequently
verified on Windows. The standard CGB SameSuite set outside the APU
(four applicable DMA cases, one interrupt case and one PPU case per
revision) has 36/36 matching passing endpoints on CGB-0 through E.
These are not a complete hardware coverage set. Decomposing all 76
suffix-eligible APU failures using the original result arrays:

| Difference | Models | Cases |
| --- | --- | ---: |
| Rising square PCM only: 00 instead of 08 or 80 | 0/B/C | 60 (309 individual bytes) |
| CH1/CH2 NRx2 glitch and volume | 0/A/B/C | 16 (four tests each) |

The two groups do not have the same model partition. For comparison,
the existing CPU WRAM DMA contention behavior separates 0/A, B and
C onward; early length-write behavior separates 0/A/B from C onward.
A global early/late revision phase cannot express these partitions.

Investigated shared signals, using the DMG CPU-B circuit as a structural
guide, not a purported CGB circuit extraction:

- CPU data clock (BELU): already consumed by OAM DMA byte transfers,
  PPU OAM arbitration, and APU trigger and wave RAM gates. Neither the
  APU nor DMA should have a parallel implementation of this signal.
- Divider and speed selection: BARA/BURE, TIMA and serial use the
  shared divider; PPU and APU dot domains remain independent of DIV
  resets. Earlier combined DIV/KEY1 counterfactuals did not resolve
  the remaining tables; some moved previously matching endpoints.
- CPU read bus precharge: STAT mode/coincidence drivers and the PCM
  envelope read aperture already use retained low pins. These are
  consumer-specific drive masks, not a global modification of the
  clock phase or every I/O read.
- CPU write receiver: the NRx2/DAC/polynomial T2 aperture uses the
  existing event scheduler, as does FF04. Early NRx2 has an existing
  precharge/direction/stop-latch mechanism, distinct from D/E's
  settled-data write. Prior T2/T3/T4 experiments made no result-table
  difference, and forcing the late path is not a validated early-model
  correction. The sixteen generic arrays require model-labelled
  evidence of this receiver's intermediate values, not another clock.

For a diagnostic-only run, logged every suppressed square PWM read in
the 60 generic failure cases and the three matching explicit 0/B/C
frequency-change cases. On each of 0, B and C, the 20 generic cases had
103 suppressed reads (79 normal speed with raw phase 0, 16 double
speed with raw phase 1, 8 double speed with raw phase 3).
The explicit passing case had one suppressed read at normal/raw 0
and one at double/raw 3. Every recorded suppression was at local APU
phase 0, DIV low two bits 2, one dot after reload, running CPU data
clock, dot phase 0, no active OAM DMA and LCD disabled. The two
explicitly measured combinations are also present in the generic
failures. Thus these shared clock/gate observations cannot distinguish
all generic failures from the known-good revision-specific cases;
16 of the 103 generic events use double/raw 1, but changing those alone
would not explain the group. No trace
instrumentation or revised PWM mask is shipped. This is a comparison
of emulator state, not a measurement of new CGB silicon.

A concrete shared-bus discrepancy *outside* the APU was found while
following the precharge signal: ordinary STAT data/operand reads
observe discharged bits at T2/T3 before T4, while normal instruction
fetch and CB suffix fetch from STAT previously sampled only the final
settled register. The candidate uses one short-lived
`cpu_bus_read_observation` driven by the existing read plan in
both read windows. It retains the existing interrupt request sample
and close-before-sample wave/OAM opcode strobe ordering. HALT-prefetch
uses the same observer. Neither the scheduler, divider, PPU, APU,
RTC, link timing, serialized state nor rewind format changes.

Two original guest programs run from real guest instructions, with
LCD disabled/restarted for every observation. A control loads STAT
as data, and the experiment jumps to STAT itself (ADD A,r) or to LCDC
(which supplies a CB prefix; STAT supplies RES 0,r). SCY supplies
the following RST 38; the guest decodes which operation executed and
records the inferred bus byte. Each pair sweeps 112 alignments,
including mode 0/2/3 transitions. Old primary/CB readback differs at
one alignment in every model/speed pair:

| Speed | Data bus | Old opcode bus | Corrected opcode bus |
| --- | --- | --- | --- |
| Normal | 80 | 82 | 80 |
| Double | 80 | 83 | 80 |

Baseline 24/24 pairs disagree; candidate 24/24 pairs agree across
all six CGB revisions, two speeds and both opcode classes (48 guest
runs, 2,688 paired observations). The control retains the old exact
transition byte, and the generator rejects missing/unexecuted samples.
The test does not alter the original 420 result arrays. Direct hardware
opcode/CB fetch measurements remain outstanding; matching the established
data-bus behavior is an internal consistency correction, not proof of
an unmeasured silicon aperture. No APU result improvements are claimed.

The existing `--early-cgb-apu` audit builds both original C++ harnesses
and now also generates these STAT sweep ROMs under its chosen output
directory. There is no new runner flag or reference rebasing. The scalar
comparison matches 420/420 accepted APU arrays/terminal times and all
48 generated STAT guest readbacks/terminal times against the optimized
candidate. Separate standard regression: 1,992 cases, zero unexpected,
four unchanged expected failures; original Mobile Adapter checks: 12/12
processes, including exact MBC3/HuC3/TAMA5 offline/attached hardware
states. All six cross-domain state/rewind replays and all 24 prior
envelope cases remain passing. Windows and direct silicon validation of
this patch remain pending.
Linux/GCC full local audit with all twenty feature options: 28,009/28,009
pinned endpoints matched; 4,547 inputs verified and all feature
harnesses passed. Including the unchanged 420 APU comparisons and
the new 48 STAT guests within the main run avoids separate audit paths.

### Shared NRx2 write receiver and envelope stop latch candidate

Baseline: the shared CPU read-bus candidate immediately above, subsequently
verified on Windows. The source change here is exclusively in the
existing APU envelope write receiver. No new clock, bus scheduler,
write phase, RTC path, save-state field, or rewind format is introduced.

First, the four remaining generic NRx2/volume failures on each of
CGB-0/A/B/C were traced at the actual guest NRx2 write and PCM read.
All 216 mismatching result bytes (54 per model: 6 CH1 glitch, 36 CH1
volume, 6 CH2 glitch, 6 CH2 volume) had the following receiver inputs:
normal speed, restart=0, EG_TICK=0, EG_STOP=0. The remaining 60 PWM
failure cases are a separate issue. The stop latch cannot explain the
216 differences in these particular executions. The pinned SameSuite
APU README identifies its generic NRx2 expectations as CGB-E
measurements, not early hardware captures. Moving T2/T3/T4 or making
early parts use the late receiver merely to match that oracle is not
a supported correction.

The relevant common signal topology is APU_WR, address-selected NRx2
latches, complemented period reload, the first volume clock gate
(EG_TICK OR EG_STOP OR period-zero), and the direction muxes for the
higher volume TFFs. The DMG-CPU B schematics by R. Galland and M.
Singer (sheets APU decode and channels 1, 2, 4,
https://iceboy.a-singer.de/doc/dmg_cpu_b_sch.pdf) are a structural
reference, not proof of CGB gate propagation delays. They show three
copies of the envelope mechanism. GoodBoy already schedules NR12,
NR22 and NR42 at the same T2 write aperture using the common
`apu_plan_cpu_write` and CPU event dispatcher. The current model
represents the receiver's precharged and settled data observations
inside that aperture; do not model those as extra machine cycles.
The existing DMG DAC/polynomial paths and CGB noise oscillator/PCM
logic are separate consumers of those same writes and are unchanged.

Following the shared receiver exposed an accidental per-port difference:
NR12 and NR22 explicitly selected `apu_square_envelope_write_path()`,
but NR42 relied on the default `precharged` argument, even on CGB.
This is not a physically established CH4 exception. The early CGB
square receiver already retains the first TFF clock during a falling
direction select while EG_STOP is high; later D/E use settled-data
write behavior instead of the full precharged-high observation.
Published SameBoy NRx2 behavior (https://github.com/LIJI32/SameBoy/blob/master/Core/apu.c)
also separates the pre-CGB-D and D/E write observations, with a common
envelope write algorithm for pulse and noise. This is corroborating
implementation evidence only, not a CGB netlist or fresh hardware
capture.

The candidate makes the existing model selection inside the single
`apu_envelope_write` receiver and removes the optional per-port
selector. CH1 and CH2 retain exactly their prior behavior. DMG, MGB,
SGB etc. continue using the precharged receiver. CH4 now uses the same
CGB revision-specific envelope receiver as its siblings, in both
native and compatibility modes. This resolves the accidental default
without changing APU_WR timing, DAC power gating, noise LFSR, stop-latch
sampling, restart, or envelope/frame clocks.

#### Generated receiver discriminator

Original guests exercise nine old/new NRx2 combinations, with natural
divider edges, independent channel setup, real speed selection and a
short maximum-PCM sampling window (64 samples) to separate envelope
volume from square PWM/noise LFSR gating. For each combination, they
record five settled volume observations: before write, after write,
after a natural envelope period, after retrigger, and after another
natural envelope period. Terminal stop is acquired by a real
period-one envelope; the harness does not assign private latch state.

For example, the upper-terminal case starts with F9 and waits before
writing F1. Inspection of the baseline trace at that write on CGB-B
found exactly the same receiver state and clock coordinate in CH2 and
CH4: vol=15, count=6, tick=0, stop=1, restart=0; normal-speed phase=2,
DIV=3430, frame-stage=2. At double speed, phase=1, DIV=5934,
frame-stage=3, also identical. Nevertheless CH2 retained volume 1
while CH4 fell to 0. Both remained stopped. There was no oscillator
offset that could account for the difference between these receivers.
The corresponding write before acquisition of EG_STOP does not
differ across channels. The following natural frame edge distinguishes
the unblocked volume (decrements) from stopped volume (holds).
Retrigger loads the new initial volume and releases EG_STOP.

| Guest observation | CH1/2 accepted | Old CH4 | Candidate CH4 |
| --- | --- | --- | --- |
| 0/A/B/C: F9 -> F1 at upper stop, after write / next tick | 1 / 1 | 0 / 0 | 1 / 1 |
| D/E: F9 -> F1 at upper stop, after write / next tick | 1 / 1 | 0 / 0 | 1 / 1 |
| 0/A/B/C: running 82 -> 82, after write / next tick | A / A | A / A | A / A |
| D/E: running 82 -> 82, after write / next tick | 8 / 8 | A / A | 8 / 8 |
| All: after upper-stop F1 retrigger / next tick | F / E | F / E | F / E |

Values are hexadecimal envelope nibbles (not signed audio amplitudes).
The accepted source passes all 24 CH1/CH2 controls, but fails all
12 CH4 guest cases. The candidate passes 36/36 guest cases, 1,620
observations, with 32 intentional CH4 observation changes (16 on
0/A/B/C and 16 on D/E). All 36 completion coordinates are identical.
This is a candidate projection based on the already accepted sibling
receiver, not a new independent physical NR42 measurement. Real
revision-labelled stopped NR42 writes remain a useful hardware
validation target.

The new guest marks the interval following the upper-terminal
direction change. The existing `cgb_apu_timing_probe` additionally
uses that original CH4 guest to save and rewind during the stopped
interval, replay across its retrigger, and compare state, PCM and
LCD under the same existing snapshot/rewind contract. There are 12
new replay runs (six revisions, two speeds), in addition to the prior
six cross-domain replays. All prior checks are retained; no additional
main-run flag, reference regeneration, test ROM distribution, or
audit-root JSON files. The new generated images are in the chosen
output run directory.

Linux/GCC: all twenty feature options, 4,547 verified inputs,
28,009/28,009 pinned endpoints, 420/420 exact APU result arrays and
terminal dots, 24/24 prior envelope-edge guests, 24/24 STAT comparisons,
36/36 new NRx2 guests, 6/6 original and 12/12 new state/rewind replays
(the final focused audit also ran the new stopped-state replay hook).
The native standard 1,992-case regression retains its four known
failures, zero unexpected; original Mobile Adapter 12/12 processes,
including exact offline/attached MBC3/HuC3/TAMA5 hardware state.
The scalar and optimized comparison matched all 420 APU endpoints
and 108 generated guest readbacks/completion coordinates (24 envelope,
48 STAT and 36 receiver). All 76 eligible early-CGB SameSuite
differences remain as previously documented. Neither the accepted
expectations nor any existing revision timing rule has been removed.
Windows and direct silicon validation of this candidate remain pending.

### NRx2 precharge and direction-selection propagation study

The next baseline is the maintainer's Windows-verified shared NRx2
receiver candidate above. The existing `APU_WR` aperture, frame
sequencer, divider and quiet-interval scheduler are unchanged.

The candidate expresses the two direction-select pins of the envelope
AO22 explicitly: either pin can enable its input, both disabled yield
zero, and both enabled OR the inputs. The first stage uses the same
period/tick/stop gate on both sides; the following stages use the
preceding TFF's Q and QN outputs. The ordinary precharge/settle
projection and existing local NR52 restart-load closure use the same
AO22 truth table. Falling direction observes the disconnected selects
before reconnecting; rising direction projects their overlap. The
existing held-first-clock exception remains exactly where it was.
No extra cycle, independent scheduler, or serialized latch is added.
This is an observation-equivalent structural change, not a new
revision-specific delay.

The already implemented DMG-B reset model gives a useful constraint,
not a CGB NRx2 timing measurement: D3 clears before DN asserts by
556/476/509 ps (CH1/2/4). Across four stages the model's select
reconnection after the falling clock is 495–612, 423–429 and 457–471
ps respectively, shorter than the model's TFF clock-to-output delays.
That supports the existing ordering assumption when the TFFs are not
being loaded. It does not identify the actual direction-rise ordering,
CPU write pin delay, or the precharge pulse width on early CGB silicon.
The existing independent Q/QN propagation during NR52 restart-load
closure is still needed and is not replaced with the settled model.

Exhaustive arithmetic comparison of settled volume predictions:
16 volumes x 16 old low nibbles x 16 new low nibbles x two receiver
profiles x stop clear/set = 16,384 combinations, zero differences.
The stopped comparison disables first-clock period-release steps.
These comparisons are algebraic equivalence, not hardware results.
All 216 previously traced unresolved NRx2 write observations have
tick, stop and restart clear; the remaining PWM failures are likewise
not established by settled-write arithmetic.

Four counterfactuals were tested privately, each on all 420 existing
SameSuite APU cases, then on the held-tick CH2 guest with CGB-B and E
at both speeds. The final column is changed PCM observations per
CGB-B speed, out of 36; all CGB-E controls match.

| Counterfactual | Changed arrays | Changed completion dots | Raw/eligible pass gain | Held tick |
| --- | ---: | ---: | ---: | ---: |
| No direction-select gap | 0 | 0 | 0 | 6 |
| Gap in both directions | 0 | 0 | 0 | 4 |
| Hold first clock for every early-CGB write | 0 | 0 | 0 | 6 |
| Keep old period gate through early precharge | 12 | 12 | 0 | 0 |

The final counterfactual changes 92 result bytes. None is retained.
In particular, the first three demonstrate that the pinned suite
alone cannot distinguish relevant propagation behavior.

The extended local audit now generates two additional guest families:

- Direct writes and real guest `$FF` intermediate writes, equal guest
  instruction time, after trigger settling and before the natural
  envelope edge. CH1/2/4, normal/double speed and all six CGB models,
  72 sweeps of 4,096 positions. 285,696 active write observations
  match the independent settled arithmetic; 9,216 DAC-off positions
  are explicitly excluded. Early direct and staged observations agree,
  whereas D/E direct and staged differ at 976 active positions per
  paired sweep. No private latch manipulation or guest-ROM fixture
  change is involved.
- Natural envelope tick before/held/after alignments at nominal
  57,000, 62,500 and 68,000 dots after trigger. Six period/direction
  combinations per channel with PCM maxima immediately after the write
  and after the next tick, yielding 36 guests and 1,296 observations.
  A private CH2 CGB-B trace at both speeds confirmed tick=0/1/0 at
  the three write positions, with stop and restart clear. The accepted
  output is distinct between 0/A/B/C and D/E, consistent across channels
  and speeds. The result is a baseline-consistency projection, not a
  new physical oracle. The previous stopped-state and cross-domain
  snapshot/rewind probes are still run.

Linux/GCC: full twenty-option local run verified 4,547 input hashes
and matched 28,009/28,009 pinned endpoints. The final focused audit
also ran the two newly integrated guest families, all 420 pinned APU
tables and dots, 24 original envelope, 48 STAT, 36 receiver, 72
precharge and 36 held-tick guests, and 12 stopped plus six cross-domain
state/rewind replays. The Windows-accepted baseline and candidate
match the complete output and completion dots of all 108 new guest
runs. Scalar and optimized builds match 636 complete readbacks and
completion coordinates (420 pinned and 216 generated). The native
1,992-case regression retains its four known failures, zero
unexpected. All 12 original Mobile Adapter processes pass, including
exact offline/attached MBC3/HuC3/TAMA5 hardware state.

All 76 previously documented eligible early-CGB SameSuite failures
remain. No new pass is claimed; no pinned reference is regenerated.
The next evidence needed is a revision-labelled real-hardware sweep
of NRx2 writes around natural EG_TICK and EG_STOP transitions and
possibly overlapping precharge/settled phase changes, rather than
assuming DMG-B reset propagation delays also apply to early CGB writes.
Windows and physical-silicon validation of this candidate are pending.
