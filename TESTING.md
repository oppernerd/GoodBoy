# Testing GoodBoy

Testing protocol and local reference matrix for GoodBoy 1.8.0.
Feature-freeze verification was completed on Windows on 2 January 2027.
The detailed full-model reference numbers originate from the corrected
1.6.0 full audit (31 December 2026) and remain the regression baseline.

## 1. Testing protocols

### Scope and execution

| Environment | Coverage |
| --- | --- |
| Local full-model audit | 58,522 canonical ROM/model cases, including guest-result, image, numeric, audio and endpoint-reference checks |
| [Release infrastructure](https://github.com/oppernerd/GoodBoy/tree/release-infrastructure) | Smaller pinned redistributable fixture gate, 816 ROMs × 13 models = 10,608 cases per build |
| Integration testing | Generated guest programs, native C++ device harnesses, socket peers, shared RTC and serialization checks |
| Native desktop smoke tests | Actual Windows/Linux display, audio, input, menus, persistence and device workflows |

The physical models are DMG-0/A/B/C, MGB, SGB1/SGB2 and CGB-0/A/B/C/D/E.
CGB native/compatibility operation follows the ROM header and selected
physical model. Run every retained ROM on every model except the explicitly
excluded combinations below. A negative expectation is still a test:
when a ROM is capable of executing on the model, run it even if a different
result is expected.

The v7 collection and rebuilt AGE, GBMicrotest and SameSuite inputs
originally contained 5,151 pinned ROM paths (66,963 possible cases). The
final local audit retains 5,150 paths and 58,522 cases:

| Exclusion | Cases removed |
| --- | ---: |
| Blargg standalone `oam_bug/rom_singles/7-timing_effect.gb`, all 13 models; the combined OAM ROM remains | 13 |
| 1,204 CGB-only Gambatte numeric ROMs which cannot execute their test on the seven monochrome models; all six CGB runs are retained | 8,428 |
| **Total** | **8,441** |

Each monochrome model runs 3,946 cases and each CGB model runs 5,150.
Exclusion is pinned in `reference/excluded-cases.json.gz`; it is not
inferred dynamically from the current test result. There is no global
exclusion of CGB-labelled tests on monochrome hardware. Rebuilt and
published variants are counted separately when both are pinned, then
grouped by suite in the tables. Overlapping CI cases are not added to
the local case count.

The local harness instruments a private copy of production source with
test-only SDL/ImGui stand-ins, counts guest dots and bypasses host frame
delivery. The CI runner uses the production core and dummy audio.
Neither substitutes another CPU, PPU, APU, RTC or scheduler. Guest timing
is evaluated in emulated clocks, not host elapsed seconds; test saves
and output are isolated from the user's battery files.

### ROM suites and result protocols

| Suite | What is tested | Result protocol |
| --- | --- | --- |
| [Mooneye](https://github.com/Gekkio/mooneye-test-suite) and [Wilbertpol](https://github.com/wilbertpol/mooneye-gb) | CPU, interrupts, timers, DMA, PPU, serial, startup and mappers | Terminal registers, older Wilbertpol completion marker/serial result, registered model expectations |
| [SameSuite](https://github.com/LIJI32/SameSuite) | APU sweep, envelope, wave RAM, divider and PCM; DMA, PPU, SGB commands | Terminal registers and embedded CGB APU WRAM result arrays |
| [GBMicrotest](https://github.com/aappleby/GBMicrotest) | Fine-grained CPU, timer, bus, PPU and APU | Guest HRAM result byte; sprite test uses its own terminal loop/VRAM result |
| [AGE](https://github.com/c-sp/age-test-roms) | Revision-specific LCD, bus, DMA, interrupt and speed-switch behavior | Terminal register or model-labelled image; explicit failed-screen freeze path |
| [Gambatte](https://github.com/pokemon-speedrunning/gambatte-core) | CPU/PPU/APU and bus behavior | Filename-encoded hexadecimal results, LCD image or audio activity |
| [Mealybug](https://github.com/mattcurrie/mealybug-tearoom-tests) | LCD register changes, FIFO, scroll and window timing | Model-labelled reference image where available |
| DMG Acid2, CGB Acid2, CGB Acid Hell, Bully and Strikethrough | Rendering, priorities, OAM and visual timing | Pixel-for-pixel reference comparison |
| [Blargg](https://github.com/retrio/gb-test-roms) | CPU instructions, instruction/memory timing, HALT, sound and OAM | Suite-specific screen, serial or cartridge result; local pinned endpoint where no decoded scorer exists |
| MBC3 Tester, RTC3Test | MBC3 banking and RTC behavior | Bounded pinned guest endpoint |
| Little Things GB, Scribbltests and Turtle Tests | Additional display, timing and diagnostic workloads | Bounded pinned guest endpoint |
| GoodBoy-generated release fixtures | Revision-specific bus/PPU behavior | Manifest-defined outcome, deterministic ROM bytes, register/WRAM check |

Use the pinned suite versions identified by the local ROM SHA-256 manifest
and the release fixture manifest. The test corpus is not distributed with
the emulator. In particular, rebuild GBMicrotest from its pinned source
(WLA-DX 10.9); use the pinned AGE and SameSuite RGBDS 1.0.4 builds and
timing-compatible source corrections, not arbitrary precompiled ROMs.

- **Register tests:** recognize the suite's terminal instruction and
  success signature B/C/D/E/H/L = 03 05 08 0D 15 22 (hex). Six 42h
  bytes are a common explicit failure signature. Older Wilbertpol ROMs
  use a separate marker; AGE's failure path sets B=0 and enters the
  failed-screen freeze loop.
- **GBMicrotest:** FF82 = 01 on success, FF on failure; FF80/FF81
  equality alone does not establish a pass. At the pinned revision
  `ppu_spritex_vs_scx` uses VRAM 8000h = 55h and the success loop
  near 376Bh rather than the standard flag.
- **Numeric tests:** interpret filename-encoded expected hexadecimal
  values and compare the terminal value or LCD pattern. Gambatte's
  standard capture corresponds to 15 LCD frames (1,053,360 guest dots);
  the existing extended numeric scorer retains its established budget.
- **Images:** compare the complete 160 × 144 guest LCD against the
  appropriate reference, never a scaled host window. The appropriate
  shade or native RGB555 buffer is used; AGE/Acid RGB555 channels expand
  with `(v << 3) | (v >> 2)`, Gambatte uses its reference color matrix.
  Model-labelled references take precedence where available; alternative
  captures are compared when no selected capture exists. Exact image
  success requires zero differing pixels.
- **Audio:** Gambatte audio tests score the specified active/silent
  output using PCM amplitude range, not analog fidelity.
- **Reference endpoints:** compare the existing pinned fingerprint,
  which includes CPU registers, memory, CGB VRAM bank 1, halt/crash state,
  PCM and LCD buffers; additionally compare endpoint fields/clock counts
  and SameSuite embedded WRAM readbacks. An exact endpoint-only comparison
  is a regression result, not a new screenshot or hardware measurement.

### Running the local audit

Use the current audit kit with its matching `reference/` directory.
Required: Python 3, NumPy, Pillow and a C++20 compiler (GCC on Linux,
native MSVC on Windows, or MinGW-w64 with `--toolchain gcc`).
On Windows use the **x64 Native Tools Command Prompt for Visual Studio**.

Linux:

```sh
python3 -m pip install numpy Pillow
python3 run.py --source /path/to/GoodBoy \
  --v7 /path/to/game-boy-test-roms-v7.0 \
  --micro /path/to/compiled-gbmicrotest \
  --same /path/to/compiled-samesuite \
  --age /path/to/compiled-age --out audit-new --jobs 8
```

Windows:

```bat
py -3 -m pip install numpy Pillow
py -3 run.py --source C:\src\GoodBoy --v7 C:\tests\v7 --micro C:\tests\micro --same C:\tests\same --age C:\tests\age --out audit-new --jobs 8
```

Use a new empty output directory. The AGE path is the parent of its
build directory; SameSuite and GBMicrotest point to their compiled roots.
The script verifies the input hashes and matching classifier/reference
versions before executing the matrix. `--limit 100` is a smoke test only.
Full runs include all existing rescores and generated CGB APU probes
without additional classification-specific ROM runs or addon audits.

The primary flow is:

1. Verify the pinned input identities and reference data.
2. Run the existing endpoint matrix.
3. Complete its numeric, media, register and AGE rescore reports.
4. Join those reports to the primary ROM/model cases and calculate the
   four final classifications and totals.
5. Check the original regression references and generated timing/state
   probes; any changed reference or unexpected verdict fails the audit.

Reports are under the chosen output directory's `logs/`:

| File | Contents |
| --- | --- |
| `corpus-v7.jsonl` | Actual and pinned endpoint fields, including historical budget rows |
| `numeric-score.jsonl` | Numeric result comparisons |
| `media-score.jsonl` | Images and audio activity |
| `register-select.jsonl`, `age-images.jsonl` | Additional register and image results |
| `model-results.jsonl` | Final expected and actual binary result, classification, source of evidence and reference match per ROM/model |
| `model-summary.json` | Final totals and per-suite/model statistics, produced after rescore |
| `primary-apu-probes.json` and probe logs | Generated guest timing/state checks |

Completed saved logs can be reclassified using `--resume-rescore`
only with the compatible kit and all required reports available.
Compressed reference JSONL files remain under `reference/`, never
generated into the kit root. Do not refresh reference values just to
make the gate green.

### Running the release regression

In a checkout of the separate **release-infrastructure** branch:

```sh
git worktree add --detach ../GoodBoy-source master
cmake -S ../GoodBoy-source -B build -DCMAKE_PROJECT_GoodBoy_INCLUDE="$PWD/tests/regression.cmake"
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

The runner validates the fixture archive, manifest, and generated PPU
fixture bytes before testing. The report is `build/regression-results.json`.
Native CI tests Windows x86, Windows x64, and Ubuntu 24.04 amd64
separately. A tagged source revision is required. **Verify release X.Y.Z**
builds and tests without publication; **Release X.Y.Z** also permits draft
attachment. See the [release infrastructure instructions](https://github.com/oppernerd/GoodBoy/tree/release-infrastructure#readme).

### Integration and native verification

The fixture and corpus tests are complemented by existing guest and host
probes. Generated CGB APU probes are part of the full local run; other
feature probes use the existing switches in the portable audit.

| Scope | Checks |
| --- | --- |
| Shared scheduler | CPU bus phases, PPU/STAT/DMA, APU envelope/PCM and divider events; quiet and active paths at identical guest-clock boundaries, including scalar-equivalent interior VBlank scanlines and register/DMA/restore boundaries |
| Shared RTC | MBC3/MBC30, HuC3, TAMA5, TPP1 advancement, latch, clock wrap, battery persistence, offline catch-up, pause/fast-forward/state policies, alarm dispatch and linked/offline equivalence |
| Save states and rewind | State round trips, partial/complete frame boundaries, pending guest transactions, invalid-state rejection, deterministic replay, RTC retention/restoration, v1/v2 archive compatibility, optional timestamp corruption and read-only framebuffer extraction; slot checks in `--debugger-workflow` |
| Desktop presentation and settings | Per-ROM and global preference inheritance, model/compatibility reset behavior, Game Boy Light palette and monochrome slot/screenshot output; ROM library scanning, cancellation, ROM identity and battery backup/restore; `--debugger-workflow` and native smoke tests |
| Cartridge controllers | Banking, persistent flash, mapper reset, EEPROM completed-command latches, write cycles, motion and rumble; TAMA5 minute/hour latches and shared-RTC invalidation; `--mmm01 --mbc6 --tpp1` and pinned cartridge fixtures |
| MGB / SGB | Boot identity, frame cadence, link constraints, multiplayer, commands, border, palette, masks, transfer capture/hold timing, consecutive transfers and state; `--mgb --sgb1 --sgb --sgb-extended` |
| Printer and Camera | Printer packets, guest-dot timeout/recovery, busy/INIT/BREAK, print/feed and PNG export; Camera capture timing, relative gain, signed offset and album validation; `--printer --camera --camera-album` |
| Mobile Adapter | EEPROM, ACK/footer and checksum retries, DNS/redirect/direct connection, fragmented transfers, socket ID on TCP DATA_END, trace privacy, MAGB-TestSuite HTTP/raw TCP and direct P2P calls with and without ISP, idle attachment and compatible/incompatible ROM loads across all models; `--mobile --mobile-profile --mobile-packet --mobile-mail-trace --mobile-interop` |
| BGB and infrared | Guest-timed serial and optical transfers, peer pause, reconnect/reset, name resolution and IPv6, short pulse detection; `--infrared --mobile-interop` |
| Cheats, debugger and input movies | ROM/RAM behavior, watchpoints, named watches, mapped-byte value search, breakpoint predicates, symbol/trace handling, passive memory captures/comparison, movie file inspection, digital/MBC7/static Camera input replay, final digest, live RTC and battery isolation; `--cheats --debugger-workflow --input-movie` |
| HuC3 tone and alarm interactions | Bounded programmable tones, accepted/rejected MCU calendar writes, shifted alarm times, repeating-day and rollover behavior, coincident command/alarm deadlines, SGB1 crystal-to-guest timing and tone restoration, state/rewind and offline catch-up; `--huc3-tone` |
| Serial monitor | Bounded host log, routing, binary formatting, capture while hidden, clear, reset and save-state isolation; included in `--debugger-workflow` |

RTC checks use the same advancement/persistence and alarm path for every
clocked cartridge. Quiet-span checks require that no event deadline
be skipped. Captures preserve pending guest transactions and clock phases;
host sockets are not serialized into the guest state.

Input movies verify initial state, ordered guest inputs, exact MBC7 motion
source samples, a static normalized Camera source, checksum and restoration
of the pre-playback guest battery state. Camera deadlines remain in guest
clocks, with exposure normalized at capture-start speed. HuC3 uses the
shared alarm dispatch. Optical receiver tests include short pulses, six
CGB revisions, normal/double speed and replay. Use the existing feature
switches with the current local kit; the MAGB-TestSuite ROM and local
REON fixtures must be supplied separately for their respective tests.
No separate classifier or extra primary ROM matrix is needed.

Generated CGB timing probes cover CPU read-bus/STAT, NRx2 shared receivers,
precharge/direction selection, held ticks and envelope stop/replay. These
are guest-observable checks, not a physical silicon netlist.

Native smoke testing additionally verifies actual graphics/audio, open
and replace ROM, reset into each hardware family, window/input/hotkeys,
storage, state/rewind, link and peripherals. Run the independent three
release builds before publishing.

## 2. Test classification

Every retained local case has one expected result and one actual result:
pass or fail. A pass is required unless an explicit negative expectation
is pinned for that ROM/model (for example a revision selector or documented
hardware discrepancy). Expected negative results are not skipped tests.

| Expected result | Actual result | Verdict | Metric |
| --- | --- | --- | --- |
| Pass | Pass | PASS | Correct |
| Fail | Fail | EXPECTED_FAIL (XFAIL) | Correct |
| Pass | Fail | FAIL | Incorrect |
| Fail | Pass | XPASS | Incorrect |

Final verdicts are calculated **after rescore**. A matching image or
numeric/audio result contributes a pass; a mismatch contributes a fail.
For a known expected negative, a mismatch is correct only when the required
reference and independent regression checks also agree. A newly passing
test that is explicitly expected to fail is an XPASS, not an improvement.
For an endpoint-only case the exact pinned comparison supplies the
regression verdict; do not describe it as an independently decoded test
screen. The same principle applies to documented negative guest results:
the harness recognizing a failed terminal path is not a hang.

The final metric is

```
(PASS + EXPECTED_FAIL) / (PASS + EXPECTED_FAIL + FAIL + XPASS) × 100
```

Raw pass = PASS + XPASS; raw fail = FAIL + EXPECTED_FAIL. Expected pass =
PASS + FAIL; expected fail = EXPECTED_FAIL + XPASS. There is no fifth
classification in the final local matrix. Incompatible/non-executed cases
are removed from the denominator explicitly, not counted as passes.
Missing/corrupt reports and changed pinned observations are separate
hard regression errors; they cannot be accepted simply by matching a
binary classification.

A positive regression score is agreement with the retained observations
and expectations, not independent evidence that every game or hardware
revision is perfectly emulated.

## 3. Mislabeled or ambiguous older tests

| Test or family | Correct interpretation |
| --- | --- |
| Wilbertpol `boot_regs-dmg.gb` | Its AF=01B0, BC=0013, DE=00D8, HL=014D, SP=FFFE oracle is DMG-ABC, not DMG-0. The independent DMG-0 boot test uses its own expectations. |
| Wilbertpol LY/STAT readout C/GS suffixes | Older filenames predate the CGB revision split. For `ly00_mode1_2-C`, `ly_lyc-C`, `ly_lyc_0-C`, `ly_lyc_144-C`, `ly_lyc_153-C` and `ly_new_frame-C`, positive expectations are D/E. For `ly00_mode0_2-GS`, `ly00_mode1_0-GS`, `ly_lyc-GS`, `ly_lyc_0-GS`, `ly_lyc_144-GS`, `ly_lyc_153-GS` and `ly_new_frame-GS`, positive expectations include monochrome and CGB-0/A/B/C. LY/LYC write tests retain their original selection. |
| Mooneye `stat_irq_blocking` | Despite the generic filename, its [upstream source](https://github.com/Gekkio/mooneye-test-suite/blob/1ae00bf/acceptance/ppu/stat_irq_blocking.s) explicitly lists DMG-0 as failing. This is a required negative. |
| SameSuite PCM and wave RAM | PCM12/34-dependent tests have CGB expectations, but `div_write_trigger`, `div_write_trigger_10`, `channel_3_wave_ram_dac_on_rw` and `channel_3_wave_ram_locked_write` also test behavior possible on monochrome hardware. The latter uses the DMG-C hardware result and shared monochrome fetch aperture. `channel_1_sweep_restart_2` is a documented negative on CGB-D. |
| GBMicrotest `halt_op_dupe_delay`, `stat_write_glitch_l154_d` | The pinned original oracles disagree with DMG-B/C reference behavior. Preserve the documented negative and original test bytes. |
| Nine rebuilt SameSuite timing-sensitive ROMs | Modern RGBDS no longer automatically shortens certain high-memory LDs to LDH. Explicit LDH writes restore published instruction lengths and timing; embedded expected bytes are unchanged. Both archived and corrected rebuilt cases remain pinned. |

Expectations and provenance are kept in the local primary matrix and the
release manifest. The [BDM hardware result collection](https://mattcurrie.com/bdm-demo/test-results)
helps disambiguate revision-labelled tests; family expectations are not
claims of separate measurements on every SoC revision.

## 4. Full test matrix

The detailed local reference numbers below are from the corrected Linux/GCC
full audit for 1.6.0. Only the known Blargg standalone and non-executable
Gambatte configurations are excluded. The CGB-D Acid Hell result is a
correct negative (see section 5). No emulator source changes were needed
to obtain those final classifications. The full Windows regression
suite passed on the 1.8.0 feature-freeze snapshot. The established reference
figures remain unchanged; they are not a separately measured 1.8.0 Linux
full-corpus run or a new numerical Windows report.

| Measure | Result |
| --- | ---: |
| Positive results (PASS) | 51,986 |
| Correct negatives (EXPECTED_FAIL) | 6,536 |
| Unexpected failures (FAIL) | 0 |
| Unexpected passes (XPASS) | 0 |
| **Canonical cases** | **58,522** |
| **Final metric** | **100%** |
| Retained endpoint comparisons | 60,230 / 60,230 |
| Independent rescore comparisons | 39,360 / 39,360 |
| Canonical reference agreement | 58,522 / 58,522 |

Evidence sources: **37,332** cases use independent rescore results,
**17,961** use decoded guest results and **3,229** use existing
endpoint-reference checks. These are disjoint case counts and sum to
58,522. The endpoint and rescore comparison totals include repeated
budget/oracle comparisons and must not be added as independent cases.

### Totals by suite

| Suite | Raw pass | Raw fail | Expected pass | Expected fail | Unexpected pass | Unexpected fail | Metric |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| AGE | 640 | 621 | 640 | 621 | 0 | 0 | 100% |
| Blargg | 726 | 15 | 726 | 15 | 0 | 0 | 100% |
| Bully | 11 | 2 | 11 | 2 | 0 | 0 | 100% |
| CGB Acid Hell | 5 | 8 | 5 | 8 | 0 | 0 | 100% |
| CGB Acid2 | 6 | 7 | 6 | 7 | 0 | 0 | 100% |
| DMG Acid2 | 13 | 0 | 13 | 0 | 0 | 0 | 100% |
| Gambatte | 35,152 | 2,232 | 35,152 | 2,232 | 0 | 0 | 100% |
| GBMicrotest | 11,586 | 1,752 | 11,586 | 1,752 | 0 | 0 | 100% |
| Little Things GB | 26 | 0 | 26 | 0 | 0 | 0 | 100% |
| MBC3 Tester | 13 | 0 | 13 | 0 | 0 | 0 | 100% |
| Mealybug | 369 | 86 | 369 | 86 | 0 | 0 | 100% |
| Mooneye | 1,224 | 271 | 1,224 | 271 | 0 | 0 | 100% |
| Mooneye (Wilbertpol) | 1,291 | 282 | 1,291 | 282 | 0 | 0 | 100% |
| RTC3Test | 13 | 0 | 13 | 0 | 0 | 0 | 100% |
| SameSuite | 768 | 1,260 | 768 | 1,260 | 0 | 0 | 100% |
| Scribbltests | 104 | 0 | 104 | 0 | 0 | 0 | 100% |
| Strikethrough | 13 | 0 | 13 | 0 | 0 | 0 | 100% |
| Turtle Tests | 26 | 0 | 26 | 0 | 0 | 0 | 100% |
| **All** | **51,986** | **6,536** | **51,986** | **6,536** | **0** | **0** | **100%** |

### Totals by model

| Model | Raw pass | Raw fail | Expected pass | Expected fail | Unexpected pass | Unexpected fail | Metric |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| DMG-0 | 3,187 | 759 | 3,187 | 759 | 0 | 0 | 100% |
| DMG-A | 3,444 | 502 | 3,444 | 502 | 0 | 0 | 100% |
| DMG-B | 3,444 | 502 | 3,444 | 502 | 0 | 0 | 100% |
| DMG-C | 3,447 | 499 | 3,447 | 499 | 0 | 0 | 100% |
| MGB | 3,444 | 502 | 3,444 | 502 | 0 | 0 | 100% |
| SGB1 | 3,375 | 571 | 3,375 | 571 | 0 | 0 | 100% |
| SGB2 | 3,375 | 571 | 3,375 | 571 | 0 | 0 | 100% |
| CGB-0 | 4,690 | 460 | 4,690 | 460 | 0 | 0 | 100% |
| CGB-A | 4,760 | 390 | 4,760 | 390 | 0 | 0 | 100% |
| CGB-B | 4,726 | 424 | 4,726 | 424 | 0 | 0 | 100% |
| CGB-C | 4,730 | 420 | 4,730 | 420 | 0 | 0 | 100% |
| CGB-D | 4,695 | 455 | 4,695 | 455 | 0 | 0 | 100% |
| CGB-E | 4,669 | 481 | 4,669 | 481 | 0 | 0 | 100% |
| **All** | **51,986** | **6,536** | **51,986** | **6,536** | **0** | **0** | **100%** |

### Complete suite × model matrix

Each cell is **raw pass / raw fail · expected pass / expected fail · final
metric**. Since there are zero unexpected results in this snapshot, both
pairs agree. An expected failure is counted as a correct result, not a
raw pass.

#### Monochrome hardware

| Suite | DMG-0 | DMG-A | DMG-B | DMG-C | MGB | SGB1 | SGB2 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| AGE | 29 / 68 · 29 / 68 · 100% | 29 / 68 · 29 / 68 · 100% | 29 / 68 · 29 / 68 · 100% | 32 / 65 · 32 / 65 · 100% | 29 / 68 · 29 / 68 · 100% | 29 / 68 · 29 / 68 · 100% | 29 / 68 · 29 / 68 · 100% |
| Blargg | 56 / 1 · 56 / 1 · 100% | 56 / 1 · 56 / 1 · 100% | 56 / 1 · 56 / 1 · 100% | 56 / 1 · 56 / 1 · 100% | 56 / 1 · 56 / 1 · 100% | 56 / 1 · 56 / 1 · 100% | 56 / 1 · 56 / 1 · 100% |
| Bully | 0 / 1 · 0 / 1 · 100% | 1 / 0 · 1 / 0 · 100% | 1 / 0 · 1 / 0 · 100% | 1 / 0 · 1 / 0 · 100% | 1 / 0 · 1 / 0 · 100% | 1 / 0 · 1 / 0 · 100% | 1 / 0 · 1 / 0 · 100% |
| CGB Acid Hell | 0 / 1 · 0 / 1 · 100% | 0 / 1 · 0 / 1 · 100% | 0 / 1 · 0 / 1 · 100% | 0 / 1 · 0 / 1 · 100% | 0 / 1 · 0 / 1 · 100% | 0 / 1 · 0 / 1 · 100% | 0 / 1 · 0 / 1 · 100% |
| CGB Acid2 | 0 / 1 · 0 / 1 · 100% | 0 / 1 · 0 / 1 · 100% | 0 / 1 · 0 / 1 · 100% | 0 / 1 · 0 / 1 · 100% | 0 / 1 · 0 / 1 · 100% | 0 / 1 · 0 / 1 · 100% | 0 / 1 · 0 / 1 · 100% |
| DMG Acid2 | 1 / 0 · 1 / 0 · 100% | 1 / 0 · 1 / 0 · 100% | 1 / 0 · 1 / 0 · 100% | 1 / 0 · 1 / 0 · 100% | 1 / 0 · 1 / 0 · 100% | 1 / 0 · 1 / 0 · 100% | 1 / 0 · 1 / 0 · 100% |
| Gambatte | 2,062 / 258 · 2,062 / 258 · 100% | 2,083 / 237 · 2,083 / 237 · 100% | 2,083 / 237 · 2,083 / 237 · 100% | 2,083 / 237 · 2,083 / 237 · 100% | 2,083 / 237 · 2,083 / 237 · 100% | 2,062 / 258 · 2,062 / 258 · 100% | 2,062 / 258 · 2,062 / 258 · 100% |
| GBMicrotest | 800 / 226 · 800 / 226 · 100% | 1,022 / 4 · 1,022 / 4 · 100% | 1,022 / 4 · 1,022 / 4 · 100% | 1,022 / 4 · 1,022 / 4 · 100% | 1,022 / 4 · 1,022 / 4 · 100% | 970 / 56 · 970 / 56 · 100% | 970 / 56 · 970 / 56 · 100% |
| Little Things GB | 2 / 0 · 2 / 0 · 100% | 2 / 0 · 2 / 0 · 100% | 2 / 0 · 2 / 0 · 100% | 2 / 0 · 2 / 0 · 100% | 2 / 0 · 2 / 0 · 100% | 2 / 0 · 2 / 0 · 100% | 2 / 0 · 2 / 0 · 100% |
| MBC3 Tester | 1 / 0 · 1 / 0 · 100% | 1 / 0 · 1 / 0 · 100% | 1 / 0 · 1 / 0 · 100% | 1 / 0 · 1 / 0 · 100% | 1 / 0 · 1 / 0 · 100% | 1 / 0 · 1 / 0 · 100% | 1 / 0 · 1 / 0 · 100% |
| Mealybug | 19 / 16 · 19 / 16 · 100% | 28 / 7 · 28 / 7 · 100% | 28 / 7 · 28 / 7 · 100% | 28 / 7 · 28 / 7 · 100% | 28 / 7 · 28 / 7 · 100% | 28 / 7 · 28 / 7 · 100% | 28 / 7 · 28 / 7 · 100% |
| Mooneye | 96 / 19 · 96 / 19 · 100% | 98 / 17 · 98 / 17 · 100% | 98 / 17 · 98 / 17 · 100% | 98 / 17 · 98 / 17 · 100% | 98 / 17 · 98 / 17 · 100% | 98 / 17 · 98 / 17 · 100% | 98 / 17 · 98 / 17 · 100% |
| Mooneye (Wilbertpol) | 99 / 22 · 99 / 22 · 100% | 101 / 20 · 101 / 20 · 100% | 101 / 20 · 101 / 20 · 100% | 101 / 20 · 101 / 20 · 100% | 101 / 20 · 101 / 20 · 100% | 101 / 20 · 101 / 20 · 100% | 101 / 20 · 101 / 20 · 100% |
| RTC3Test | 1 / 0 · 1 / 0 · 100% | 1 / 0 · 1 / 0 · 100% | 1 / 0 · 1 / 0 · 100% | 1 / 0 · 1 / 0 · 100% | 1 / 0 · 1 / 0 · 100% | 1 / 0 · 1 / 0 · 100% | 1 / 0 · 1 / 0 · 100% |
| SameSuite | 10 / 146 · 10 / 146 · 100% | 10 / 146 · 10 / 146 · 100% | 10 / 146 · 10 / 146 · 100% | 10 / 146 · 10 / 146 · 100% | 10 / 146 · 10 / 146 · 100% | 14 / 142 · 14 / 142 · 100% | 14 / 142 · 14 / 142 · 100% |
| Scribbltests | 8 / 0 · 8 / 0 · 100% | 8 / 0 · 8 / 0 · 100% | 8 / 0 · 8 / 0 · 100% | 8 / 0 · 8 / 0 · 100% | 8 / 0 · 8 / 0 · 100% | 8 / 0 · 8 / 0 · 100% | 8 / 0 · 8 / 0 · 100% |
| Strikethrough | 1 / 0 · 1 / 0 · 100% | 1 / 0 · 1 / 0 · 100% | 1 / 0 · 1 / 0 · 100% | 1 / 0 · 1 / 0 · 100% | 1 / 0 · 1 / 0 · 100% | 1 / 0 · 1 / 0 · 100% | 1 / 0 · 1 / 0 · 100% |
| Turtle Tests | 2 / 0 · 2 / 0 · 100% | 2 / 0 · 2 / 0 · 100% | 2 / 0 · 2 / 0 · 100% | 2 / 0 · 2 / 0 · 100% | 2 / 0 · 2 / 0 · 100% | 2 / 0 · 2 / 0 · 100% | 2 / 0 · 2 / 0 · 100% |
| **Total** | **3,187 / 759 · 3,187 / 759 · 100%** | **3,444 / 502 · 3,444 / 502 · 100%** | **3,444 / 502 · 3,444 / 502 · 100%** | **3,447 / 499 · 3,447 / 499 · 100%** | **3,444 / 502 · 3,444 / 502 · 100%** | **3,375 / 571 · 3,375 / 571 · 100%** | **3,375 / 571 · 3,375 / 571 · 100%** |

#### Color hardware

| Suite | CGB-0 | CGB-A | CGB-B | CGB-C | CGB-D | CGB-E |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| AGE | 73 / 24 · 73 / 24 · 100% | 73 / 24 · 73 / 24 · 100% | 73 / 24 · 73 / 24 · 100% | 73 / 24 · 73 / 24 · 100% | 69 / 28 · 69 / 28 · 100% | 73 / 24 · 73 / 24 · 100% |
| Blargg | 56 / 1 · 56 / 1 · 100% | 56 / 1 · 56 / 1 · 100% | 54 / 3 · 54 / 3 · 100% | 56 / 1 · 56 / 1 · 100% | 56 / 1 · 56 / 1 · 100% | 56 / 1 · 56 / 1 · 100% |
| Bully | 0 / 1 · 0 / 1 · 100% | 1 / 0 · 1 / 0 · 100% | 1 / 0 · 1 / 0 · 100% | 1 / 0 · 1 / 0 · 100% | 1 / 0 · 1 / 0 · 100% | 1 / 0 · 1 / 0 · 100% |
| CGB Acid Hell | 1 / 0 · 1 / 0 · 100% | 1 / 0 · 1 / 0 · 100% | 1 / 0 · 1 / 0 · 100% | 1 / 0 · 1 / 0 · 100% | 0 / 1 · 0 / 1 · 100% | 1 / 0 · 1 / 0 · 100% |
| CGB Acid2 | 1 / 0 · 1 / 0 · 100% | 1 / 0 · 1 / 0 · 100% | 1 / 0 · 1 / 0 · 100% | 1 / 0 · 1 / 0 · 100% | 1 / 0 · 1 / 0 · 100% | 1 / 0 · 1 / 0 · 100% |
| DMG Acid2 | 1 / 0 · 1 / 0 · 100% | 1 / 0 · 1 / 0 · 100% | 1 / 0 · 1 / 0 · 100% | 1 / 0 · 1 / 0 · 100% | 1 / 0 · 1 / 0 · 100% | 1 / 0 · 1 / 0 · 100% |
| Gambatte | 3,446 / 78 · 3,446 / 78 · 100% | 3,461 / 63 · 3,461 / 63 · 100% | 3,461 / 63 · 3,461 / 63 · 100% | 3,471 / 53 · 3,471 / 53 · 100% | 3,415 / 109 · 3,415 / 109 · 100% | 3,380 / 144 · 3,380 / 144 · 100% |
| GBMicrotest | 780 / 246 · 780 / 246 · 100% | 802 / 224 · 802 / 224 · 100% | 802 / 224 · 802 / 224 · 100% | 802 / 224 · 802 / 224 · 100% | 786 / 240 · 786 / 240 · 100% | 786 / 240 · 786 / 240 · 100% |
| Little Things GB | 2 / 0 · 2 / 0 · 100% | 2 / 0 · 2 / 0 · 100% | 2 / 0 · 2 / 0 · 100% | 2 / 0 · 2 / 0 · 100% | 2 / 0 · 2 / 0 · 100% | 2 / 0 · 2 / 0 · 100% |
| MBC3 Tester | 1 / 0 · 1 / 0 · 100% | 1 / 0 · 1 / 0 · 100% | 1 / 0 · 1 / 0 · 100% | 1 / 0 · 1 / 0 · 100% | 1 / 0 · 1 / 0 · 100% | 1 / 0 · 1 / 0 · 100% |
| Mealybug | 31 / 4 · 31 / 4 · 100% | 31 / 4 · 31 / 4 · 100% | 31 / 4 · 31 / 4 · 100% | 31 / 4 · 31 / 4 · 100% | 28 / 7 · 28 / 7 · 100% | 30 / 5 · 30 / 5 · 100% |
| Mooneye | 90 / 25 · 90 / 25 · 100% | 90 / 25 · 90 / 25 · 100% | 90 / 25 · 90 / 25 · 100% | 90 / 25 · 90 / 25 · 100% | 90 / 25 · 90 / 25 · 100% | 90 / 25 · 90 / 25 · 100% |
| Mooneye (Wilbertpol) | 98 / 23 · 98 / 23 · 100% | 98 / 23 · 98 / 23 · 100% | 98 / 23 · 98 / 23 · 100% | 98 / 23 · 98 / 23 · 100% | 97 / 24 · 97 / 24 · 100% | 97 / 24 · 97 / 24 · 100% |
| RTC3Test | 1 / 0 · 1 / 0 · 100% | 1 / 0 · 1 / 0 · 100% | 1 / 0 · 1 / 0 · 100% | 1 / 0 · 1 / 0 · 100% | 1 / 0 · 1 / 0 · 100% | 1 / 0 · 1 / 0 · 100% |
| SameSuite | 98 / 58 · 98 / 58 · 100% | 130 / 26 · 130 / 26 · 100% | 98 / 58 · 98 / 58 · 100% | 90 / 66 · 90 / 66 · 100% | 136 / 20 · 136 / 20 · 100% | 138 / 18 · 138 / 18 · 100% |
| Scribbltests | 8 / 0 · 8 / 0 · 100% | 8 / 0 · 8 / 0 · 100% | 8 / 0 · 8 / 0 · 100% | 8 / 0 · 8 / 0 · 100% | 8 / 0 · 8 / 0 · 100% | 8 / 0 · 8 / 0 · 100% |
| Strikethrough | 1 / 0 · 1 / 0 · 100% | 1 / 0 · 1 / 0 · 100% | 1 / 0 · 1 / 0 · 100% | 1 / 0 · 1 / 0 · 100% | 1 / 0 · 1 / 0 · 100% | 1 / 0 · 1 / 0 · 100% |
| Turtle Tests | 2 / 0 · 2 / 0 · 100% | 2 / 0 · 2 / 0 · 100% | 2 / 0 · 2 / 0 · 100% | 2 / 0 · 2 / 0 · 100% | 2 / 0 · 2 / 0 · 100% | 2 / 0 · 2 / 0 · 100% |
| **Total** | **4,690 / 460 · 4,690 / 460 · 100%** | **4,760 / 390 · 4,760 / 390 · 100%** | **4,726 / 424 · 4,726 / 424 · 100%** | **4,730 / 420 · 4,730 / 420 · 100%** | **4,695 / 455 · 4,695 / 455 · 100%** | **4,669 / 481 · 4,669 / 481 · 100%** |

### Release regression (separate gate)

The final 1.8.0 feature snapshot reproduced **10,608/10,608 pinned
reference observations** (816 ROMs across all 13 models), including
guest clock counts and WRAM results, with no hard reference differences.
All 120 paired quiet-path comparisons were unchanged, including guest
hashes, quiet counters and state payloads. The release fixture set overlaps
the local corpus and does not include the external Acid Hell image test.
It has its own manifest and runner report; do not add its counts to the
full local four-way matrix or interpret the local headless result as
a completed three-platform tagged package run.

| Focused verification | Result |
| --- | --- |
| Desktop workflows | ROM library, backup/restore, movie inspection and passive debugger memory comparison passed the existing local audit and native Windows verification. |
| SGB1/SGB2 | 17 audit modes passed, including consecutive transfers and legacy countdown state; Momotarou Collection 2 works on both models on Windows. |
| MBC7 EEPROM | Ten audit runs passed, including completed-command latches, busy timing, persistence and state. |
| TAMA5 | Atomic minute/hour latches and shared RTC carry invalidation passed the existing local audit. |
| Input movies | 45 cases passed, including 15 MBC7 and 17 Camera cases |
| Camera | Capture timing, gain/offset processing and album checks passed the existing local audit. |
| Mobile Adapter | 19 processes passed, including two MAGB-TestSuite P2P instances and exact offline/ISP/P2P RTC hardware-state comparisons; pre-attachment compatibility checked on all 13 models |
| HuC3 tone/alarm | Seven clock/model modes passed; calendar adjustment, crystal-aligned service deadlines, alarm interaction and tone-state restoration |

These focused counts are not additional curated ROM/model matrix cases.
The complete native Windows regression suite passed before the version bump;
tagged Windows x86/x64 and Linux amd64 packaging and verification remain
part of the release gate.

## 5. Oddities and limits

- **CGB-D Acid Hell:** the ROM writes 55h to FEA0h, 44h to FEB8h, then
  rejects a readback of 55h. The existing decoder returns 44h on CGB-0/A/B/C
  (address mirroring), 55h on D (independent cells), and AAh on E
  (fixed high-nibble readback). The D-specific refusal screen differs
  by 176 pixels from the shared positive image; this is the expected
  negative, not a PPU error. The six CGB traces establish the branch;
  the model behavior agrees with the documented
  [auxiliary OAM mapping](https://fileformats.org/code/firmware/gb/memory-map/)
  and [WHICH.GB](https://github.com/mattcurrie/which.gb)'s revision detection.
  Do not mirror D's cells just to obtain the other image.
- **Blargg OAM:** the single standalone `7-timing_effect.gb` is excluded
  because it cannot finish as a standalone test; the successful combined
  OAM ROM retains coverage.
- **Gambatte CGB-only numeric tests:** the pinned 1,204-ROM group cannot
  execute its test on monochrome models and is excluded only for those
  seven models. The CGB comparisons are still required.
- **AGE terminal detection:** the failure handler displays TEST FAILED!,
  sets B=0 and jumps to its freeze loop. Its formerly missed failure
  marker is interpreted as a negative result, not a non-completing test.
- **SGB boot identification:** SGB1 and SGB2 have different guest clock
  rates and startup signatures. WHICHBOOT can report a fuzzy common timing
  match while exactly identifying the register signature.
- **SGB transfer capture:** the transfer hold is not the raster capture
  delay. Capturing at hold completion produced a black screen in Momotarou
  Collection 2. Capture now uses the next complete raster; consecutive
  transfers and compatible legacy countdown states are tested in the existing
  SGB audit. The commercial ROM is not a bundled fixture.
- **REON / Mobile Trainer:** a missing standalone Date: mail header can
  hang guest email checking despite successful POP3 retrieval. Fix the
  server's missing header, not the emulator's protocol or RTC.
  See [README](README.md#reon-and-mobile-trainer-email-compatibility).
- **Mobile console output:** a Nintendo-like serial signature alone does
  not prove adapter disconnection; use the metadata-only trace. An IDE
  started from a tracing terminal can inherit its trace filename.
- **HuC3 MCU timing:** documented calendar adjustments shift supported
  programmed alarms while preserving their remaining delay. Unknown extended
  entries, unterminated tables and dates that would change the alarm format
  are left unchanged. Precise firmware service times and collision priorities
  remain unmeasured; the command/alarm checks exercise the existing nominal
  deadline behavior without inventing a second clock. HuC3 service and tone
  durations use canonical crystal timing projected onto the SGB1 guest clock.
- **Printer timing:** packet recovery and idle reset use guest-dot deadlines.
  Motor and paper-feed durations are estimates, not a physical motor model.
- **Mobile Adapter diagnostics:** the supplied MAGB-TestSuite passes buffer
  tests with the REON fixtures installed and direct P2P calls without a
  replacement server. IPv6 and relay-based Mobile P2P are not implemented.
- **Host differences and limits:** pinned raw PCM fingerprints are from
  Linux/GCC; investigate compiler-sensitive differences rather than waive
  them. The 100% metric establishes agreement with the classified reference
  matrix, not every unmeasured silicon detail, peripheral/analog response
  or commercial cartridge/service.

For implementation rationale see [ARCHITECTURE.md](ARCHITECTURE.md);
for next features see [ROADMAP.md](ROADMAP.md).
