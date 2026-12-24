# Testing GoodBoy

GoodBoy targets the original monochrome Game Boy, with **DMG-CPU B** as the
reference revision for cycle-sensitive behavior. The aim is to reproduce the
hardware, not merely to match another emulator or obtain a higher test count.

A passing test is evidence for the behavior it exercises, not a guarantee of
complete hardware accuracy. Tests written for other hardware revisions may
legitimately produce different results.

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
./build/GoodBoy -rom "/path/to/test.gb"
```

Release is the default when no build type is specified. To test a Debug
build, configure a separate directory with `-DCMAKE_BUILD_TYPE=Debug`.

On Windows, generate a Visual Studio 2022 solution with CMake (3.21+):

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release --parallel
.\build\Release\GoodBoy.exe -rom "C:\path\to\test.gb"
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

The repository is source-only: test ROMs, reference outputs, automated
regression harnesses and raw test reports are not bundled. Obtain the test
inputs from the upstream projects listed below. The desktop executable has
no general headless test-runner switch. Automated register, memory, pixel
or audio checks require your own instrumentation or an external harness
attached to the core. The procedures and result conventions below apply
also to manual checks where the suite exposes a visible result. Do not
assume that a desktop run and a headless run exercise the same host audio,
pacing or persistence paths.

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
opens the correct game, and that launching without a ROM opens a native
file chooser. Test selection of a file whose name contains spaces and
non-ASCII characters, cancellation, and a missing ROM path. Confirm that
the program exits normally when cancelling the picker, reports invalid ROM
paths instead of starting the worker, and loads valid ROMs only once.

Exercise normal window presentation, input and audio on a real desktop.
Verify keyboard and gamepad bindings, including the Linux XDG user
configuration location documented in [README.md](README.md#controls).
Check that missing or invalid binding files leave the default mappings in
place. Close the emulator cleanly and verify cartridge persistence using a
disposable ROM copy. If testing an installation on Linux, also run the
installed executable from a directory unrelated to the build or source
tree. Test both a build using an existing SDL3 installation and the pinned
automatic dependency path when changing the build system.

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
comparing revisions. The reference audit below used
[v7.0](https://github.com/c-sp/gameboy-test-roms/releases/tag/v7.0).

**Exception: always build GBMicrotest from source.** The distributed ROMs
include stale binaries; use the rebuilt ROMs instead of mixing the two sets.

| Suite | Main coverage |
| --- | --- |
| [Blargg](https://github.com/retrio/gb-test-roms) | CPU instructions, instruction/memory timing, HALT, sound, OAM corruption |
| [Mooneye](https://github.com/Gekkio/mooneye-test-suite) | CPU, interrupts, timers, DMA, PPU, boot state, cartridge behavior |
| [Mooneye (wilbertpol)](https://github.com/wilbertpol/mooneye-gb) | Additional timing and hardware observations |
| [GBMicrotest](https://github.com/aappleby/GBMicrotest) | Small cycle-sensitive CPU, bus, timer, PPU and APU observations |
| [Gambatte](https://github.com/pokemon-speedrunning/gambatte-core) | Register readbacks, audio activity, graphics and timing |
| [Mealybug Tearoom Tests](https://github.com/mattcurrie/mealybug-tearoom-tests) | PPU mode 3, mid-scanline writes, window/sprite/palette timing |
| [SameSuite](https://github.com/LIJI32/SameSuite) | APU and other fine-grained hardware behavior; check model eligibility |
| [AGE test ROMs](https://github.com/c-sp/age-test-roms) | Register accessibility, bus behavior, memory, timing and OAM |
| [dmg-acid2](https://github.com/mattcurrie/dmg-acid2) | DMG rendering, sprite priority, window and background |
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

The two GBMicrotest readbacks were reproduced by executing the unmodified
source-built ROMs in
[msinger/dmg-sim](https://github.com/msinger/dmg-sim/tree/786f8c8aaac7ae507eac2a59f2a7d3d5e91dfe66),
the reverse-engineered DMG-CPU B SystemVerilog model, using its default
propagation delays. The testbench used a minimal boot stub, accelerated
oscillator stabilization, simplified OAM/wave RAM and behavioral external
memory. These are gate-level observations, **not new measurements on a
physical console**. Diagnostic ROMs with changed expected values must not
be silently substituted for the original test suite.

## Reference regression results

| Suite | Preserved / observed passes | Notes |
| --- | ---: | --- |
| Blargg | 43 | 1 CGB-oriented expectation; 1 covered by combined ROM; 13 CGB sound entries excluded |
| Mooneye | 94 | 9 other-model entries excluded |
| Mooneye (wilbertpol) | 95 | 11 excluded |
| SameSuite | 5 | 73 excluded by the reference DMG test selection |
| Gambatte | 1873 | 1651 numeric, 133 image, 89 audio |
| AGE DMG register tests | 10 | 1 DMG-C mismatch tracked separately |
| GBMicrotest (rebuilt) | 481 / 483 | 30 manual, 2 original oracle mismatches; no code change needed |
| Mealybug | 24 / 24 | 2 DMG-B and 22 blob references; zero differing pixels |
| dmg-acid2 | Pass | Exact reference image in preceding patch validation |

A separate corrected-expectation diagnostic gives 483/483 for the scored
GBMicrotest cases; the unmodified source suite remains 481/483. The 30
manual cases are not implicitly passes.

The earlier reference matrix audit replayed all 2,229 non-GBMicrotest
matrix entries using
the same ROM hashes and emulated clock budgets. All recorded observables
matched the previous baseline, including the 2,120 previously passing
entries. The historical matrix classifications were preserved by a
differential headless run, not independently re-certified against every
physical-hardware oracle. Mealybug and rebuilt GBMicrotest were explicitly
scored again.

The historical matrix of 2,746 entries included four alternate builds of
GBMicrotest. Replacing the 513 precompiled ROMs and those four alternate
rows with the 513 source-built ROMs gives 2,742 matrix entries:

- 2,601 passing entries (2,120 preserved + 481 source-built).
- 2 known original test-oracle mismatches.
- 30 manual GBMicrotest entries.
- 107 out-of-scope entries (including the DMG-C OAM test).
- 1 model-specific Blargg expectation and 1 covered subtest.

Mealybug and dmg-acid2 are reported separately from this matrix. Do not
add these totals into a single hardware-accuracy percentage. RTC, live
BGB interoperability and host audio/pacing were not independently rerun
in that reference matrix audit, which did not modify the emulator.

A later regression of the continuous-clock reply-wait revision (23 December
2026) recorded 2,594 ROM executions, including debug-rendering repeats and
RTC result pages. The recorded result sets matched the preceding revision.
These results were also preserved across the native Linux portability work.
See [README.md](README.md#test-suite-results) for the selected suite totals,
including the AGE visual and RTC results. These are historical regression
observations, not a new count of independent passing hardware tests.
The cleaned source-only checkout was verified to build and install on
Linux; the full matrix was not rerun as part of the repository cleanup.

## Integration tests

The hardware timing suites are not sufficient for testing the desktop
frontend or external peripherals.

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
- Repeat short clean shutdown/restart cycles, including different fractional
  second phases. Check that offline time is included once and that restarting
  does not cause cumulative drift. Include a longer offline interval.
- Check both legacy v1 (23 bytes) and v2 (31 bytes) `.rtc` files, upgrading v1
  to v2 on a subsequent save. Check the fractional phase and wall timestamp
  together, including second-boundary crossing and the halted-clock case.
- Test missing, truncated, invalid and future-dated RTC files on disposable
  data. Verify validation before live-state mutation; a backward host
  adjustment must not rewind the cartridge clock.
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
SB/SC readback and the serial interrupt.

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
6. Compile the relevant debug renderer configurations. Run targeted
   integration tests whenever RTC, serial, audio, pacing, persistence
   or frontend behavior is affected.
7. Record newly passing tests and any lost pass, output change, new timeout
   or crash. Do not knowingly accept an unexplained regression. If a
   previously accepted result is shown to be wrong for DMG-B, document the
   independent evidence and the changed oracle separately.

Use a physical DMG-CPU B console where possible, or consult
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
