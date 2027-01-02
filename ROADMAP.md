# GoodBoy development roadmap

## Long-term design decisions

GoodBoy intentionally recreates the model-specific cartridge-entry state
without executing or requiring external boot firmware. Firmware-free
startup is a permanent project design choice. User-supplied boot ROM
execution is not a planned or deferred feature for any release; improve
the shared handoff using documented hardware references instead.

## 1.9.0 — safer sessions, development tools and compatibility

**Status:** Planning and development, following the published
[1.8.0 release](https://github.com/oppernerd/GoodBoy/releases/tag/1.8.0).
Native Windows verification, the full local audit and all three tagged
GitHub builds and regression suites passed for 1.8.0. Its accepted
hardware behavior, workflows and reference matrices form the baseline
for 1.9.0. Stable packages and the source version remain at 1.8.0 until
the next release preparation.

Keep the development cycle focused on useful desktop and testing
workflows that build on existing mechanisms. Hardware corrections require
a reproducible issue or concrete reference evidence; further performance
experiments remain deferred unless supported by representative gameplay
measurements demonstrating a meaningful improvement.

### Features, in order

| Priority | Feature | Scope and acceptance criteria |
| --- | --- | --- |
| 1 — complete | Battery-save checkpoints | Explicit save-battery command and opt-in periodic checkpoints (1–600 seconds, disabled by default) reuse the ordinary cartridge persistence writers at complete offline frame boundaries. Preserve shared RTC pause policy, SRAM/EEPROM, writable flash, save-state archives and rewind; exclude linked devices, movies, fast-forward and transient rewind states. Suspend automatic attempts on write failure. Verified on Windows; the existing debugger/workflow audit, 15 mapper fixtures and 45 movie modes passed, with all 10,608 pinned fixture observations and 120 quiet-path comparisons unchanged. |
| 2 — complete | Portable individual save states | The slot manager exports individual compatible slots as new `.gbstate` files and imports them to a selected slot without restoring guest state. Reuse the GBSA container, guest payload validation, ROM/model/compatibility identity, original timestamps and read-only framebuffer previews. Require explicit replacement of occupied slots and validate the observed destination under the existing archive write lock; reject corrupt or incompatible records and preserve other slots, battery files, live RTC and rewind. Verified on Windows with the full regression suite; existing core/worker checks cover legacy and native CGB previews, MBC3 RTC, MBC6 flash, 2 MiB TPP1 RAM and renamed-ROM transfers. All 10,608 pinned observations, 120 quiet-path comparisons and 45 movie modes remain accepted. |
| 3 — complete | In-memory ROM patch loading | Explicitly selected IPS/BPS patches apply to the staged ROM before normal loading, with bounded operations, BPS source/target/patch CRC checks and effective-header validation. Original files remain read-only; effective image identity drives hardware, mapper and per-ROM preferences, with isolated SRAM/EEPROM, RTC, flash, state, cheat and backup paths. Reset reapplies the patch; identical effective images from the same base path share variant storage. Verified on Windows with both patch formats and the full local regression suite; core/worker checks cover rejected inputs, variant isolation, RTC reload, writable flash, portable states, backup/restore and preferences. All 10,608 pinned observations, 120 quiet-path comparisons and 45 movie modes remained unchanged. |
| 4 — complete | Debugger navigation and run control | Passive physical ROM-bank disassembly, mapped/banked run-to-address and run-to-row, and stable CALL/conditional CALL/RST step-over use temporary execution stops at the existing pre-dispatch boundary. Step-over checks the return PC, bank and original SP; persistent breakpoints and memory watchpoints retain priority. Cancel on pause, reset/close, state restore, rewind, fast-forward and incompatible link attachment. Verified on Windows with the full regression suite; core/worker checks cover physical bank boundaries, nested calls, interrupts, bank changes, stop priority and cancellation. All 10,608 pinned observations, 120 quiet-path comparisons and 45 movie modes remained accepted. |
| 5 — complete | Scriptable input movie verification | `--verify-movie` verifies existing offline GBMOVIE v1–v3 files against a matching ROM using recorded hardware selection, the normal reader, worker and playback path, without opening the GUI, audio or links. Report ROM/model mismatch, structural errors, input-boundary failures and final-state digest agreement through a JSON result and exit code. Preserve the shared scheduler, RTC and initial-state restoration, with no battery, state-slot or preference writes and no new movie format. Verified on Windows with the full regression suite; all 55 movie audit modes passed (45 existing and 10 verification modes), including ordinary paced recordings, persistence isolation and rejection cases. All 10,608 pinned observations, 120 quiet-path comparisons and existing core/worker checks passed unchanged. |
| 6 — complete | Read-only link session diagnostics | **View → Link diagnostics** displays worker-published BGB, infrared, Printer and Mobile Adapter lifecycle, negotiation, progress, counters and last disconnect/error metadata, including before ROM load and after disconnection. Read-only host observations never service a transport, add guest clocks or change serialized state; Mobile diagnostics omit credentials, phone/profile details and packet contents. Verified on Windows with the full regression suite; all 10,608 pinned observations, 120 quiet-path comparisons, 55 movie modes, existing core/worker checks, Mobile Adapter (19), Printer (14), infrared (30), BGB pause/reconnection, DNS/IPv6 and exact linked/offline RTC comparisons passed. |
| 7 — next | Targeted compatibility review | Reproduce reported failures in actual gameplay and link sessions, including SGB transfers and Japanese Mobile Adapter titles, using user-provided ROMs and the existing diagnostics. Investigate only concrete model/peripheral differences that can be isolated against the 1.8.0 baseline. Add focused checks to the existing audit, protect both correct positives and correct negatives, and defer undocumented details rather than inventing timing or changing expectations. |

The order is provisional; individual features can be narrowed, reordered
or deferred based on technical evidence and practical value. New work is
unverified until it passes the existing regression workflow and native
Windows checks. Real-time translation and its external OCR/translation
dependencies remain deferred.

### Non-regression requirements

For every feature:

- Keep the clock-phase scheduler and certified quiet intervals shared;
  compare unchanged models and inactive feature paths against the latest
  accepted snapshot. A faster host or a new model must not weaken existing
  timing guarantees.
- Preserve the shared RTC architecture and wall-clock/guest-time policies,
  offline catch-up and battery persistence for MBC3/MBC30, HuC3, TAMA5 and TPP1.
  Any additional mapper RTC uses that same architecture.
- Exercise save states, rewind, reset, cartridge persistence, and relevant
  version/model/ROM checks. Explicitly document any required state-format
  changes; never silently load an incompatible state or modify original
  ROMs or mapping files.
- Keep BGB cable communication, network infrared, link-device exclusion,
  Game Boy Printer and Mobile Adapter behavior unchanged unless a feature
  explicitly extends that subsystem. Do not serialize socket connections,
  host controller identities, camera handles or other live host resources.
- Keep feature-specific synthetic tests in the existing local audit, and
  record native Windows verification. Keep harnesses in `harness/` and
  reference data in `reference/`; do not commit generated audit output.
  Run the full pinned fixture suite and relevant RTC/quiet-path/state/rewind/link comparisons before each
  feature is accepted.
- Retain the single primary local classification after image/audio/numeric
  rescore. Test every runnable ROM/model combination, preserve pinned
  non-runnable exclusions, and keep both reference matrices aligned when
  evidence warrants a legitimate change. An unexpected pass of a negative
  test is a regression. Do not change expectations simply to hide failures.
  Do not add a separate audit just to recheck primary reference data.

### Release gate

- [ ] Planned features are individually accepted or explicitly deferred.
- [ ] Feature-freeze native Windows verification and full local regression
      suite passed against the established reference matrix.
- [ ] Pinned feature-freeze fixtures and relevant RTC, quiet interval,
      state/rewind and link comparisons passed with no unintended changes.
- [ ] Source version and release documentation prepared.
- [ ] Confirm the versioned Windows build and tag the accepted source.
- [ ] Tagged Windows x86, Windows x64 and Linux amd64 builds, regressions,
      package integrity and manual release review complete.

### Out of scope

- Full Game Boy Advance or SNES emulation, including a complete SNES-side
  audio/code execution environment for Super Game Boy.
- Bundled commercial ROMs or built-in licensed border/art assets.
- Network or live-peripheral capture/replay without a reproducible design.
- Rewriting the shared RTC, scheduler, serial, renderer or save-state
  architecture merely to accommodate a feature.

## Published releases

### 1.8.0 — game management, reproducible workflows and hardware fidelity

**Status:** Published after Windows version verification, the full local
regression suite and all three tagged GitHub builds and regression suites
passed. The release includes the local ROM library, battery-save backup
and restore, input movie inspection, debugger memory snapshots and
comparison, SGB transfer and command refinements (including the Momotarou
Collection 2 capture correction), MBC7 EEPROM and Game Boy Camera sensor
improvements, TAMA5 read latches, HuC3 crystal-aligned command/tone timing
and Mobile Adapter pre-attachment for compatible native CGB cartridges.

All 10,608 pinned fixture observations and 120 paired quiet-path
comparisons remained unchanged at feature freeze; all 45 movie, 17 SGB,
19 Mobile Adapter, 10 EEPROM and seven HuC3 audit modes passed in the
accepted feature checks. The established 58,522-case local reference
matrix remains the baseline, including correct negatives. Experimental
performance changes were not adopted. Exact MCU firmware service timing
and analog sensor calibration remain limited by available evidence.

See the [1.8.0 release notes](https://github.com/oppernerd/GoodBoy/releases/tag/1.8.0)
and [tagged roadmap](https://github.com/oppernerd/GoodBoy/blob/1.8.0/ROADMAP.md)
for full scope and limitations.

### 1.7.0 — desktop workflows and targeted hardware refinement

**Status:** Published after Windows verification, the full local regression
suite and all three tagged GitHub builds and regression suites passed.
The release includes the disassembler bounds fix, nine-slot state manager
with read-only framebuffer previews, per-ROM preferences, debugger
workflow refinements, VBlank quiet interval optimization, Game Boy Light
presentation, deterministic MBC7 motion and static Camera input movies,
Printer protocol/timing refinements, Mobile Adapter diagnostic
interoperability and direct IPv4 P2P calls, and HuC3 MCU/alarm adjustments.
The accepted feature-freeze comparisons retained all 10,608 pinned
fixture results and 120 paired quiet-path comparisons. The existing
58,522-case local reference matrix remains the established baseline.
See the [1.7.0 release notes](https://github.com/oppernerd/GoodBoy/releases/tag/1.7.0)
and [tagged roadmap](https://github.com/oppernerd/GoodBoy/blob/1.7.0/ROADMAP.md)
for full scope and limitations.

### 1.6.0 — cartridge coverage, deterministic workflows and fidelity

**Status:** Published after Windows verification, the full local regression
suite and all three tagged GitHub builds and regression suites passed.
The major changes were TPP1 1.0 cartridge
support, deterministic offline input movies, Camera capture timing,
HuC3 programmable alarm patterns, CGB infrared receiver refinement,
model-specific APU/PPU/bus timing corrections, a unified post-rescore
reference matrix and the standalone serial monitor. The local matrix
contains 58,522 classified cases with zero unexpected passes or failures;
the separate release gate covers 10,608 pinned ROM/model cases per build.
See the [1.6.0 release notes](https://github.com/oppernerd/GoodBoy/releases/tag/1.6.0)
and [tagged roadmap](https://github.com/oppernerd/GoodBoy/blob/1.6.0/ROADMAP.md)
for the full scope and limitations.

### 1.5.0 — hardware fidelity and everyday usability

**Status:** Published. Windows version 1.5.0, local feature and regression
tests, and all three tagged GitHub verification builds and regression suites
were confirmed. The released feature set
includes MGB hardware selection, NTSC SGB1 and SGB1/SGB2 startup timing,
Game Boy Camera album/PNG export, debugger symbols and tracing/workflow,
Mobile Adapter hostname redirection and direct IPv4 mode, and BGB/IR
hostname and IPv6 endpoints. See the [1.5.0 release notes](https://github.com/oppernerd/GoodBoy/releases/tag/1.5.0)
and [tagged roadmap](https://github.com/oppernerd/GoodBoy/blob/1.5.0/ROADMAP.md)
for the full scopes and limitations. The legacy local audit assertion was reconciled in 1.6.0 and was separate
from the passing 1.5.0 release CI suite.

### 1.4.0

Game Boy Camera, SGB2 and extended controllers, MMM01, MBC6, TAMA5,
Nintendo Power GB Memory with automatic mapping, Mobile Adapter GB and
persistent configuration, and Game Genie/GameShark. See the
[1.4.0 release notes](https://github.com/oppernerd/GoodBoy/releases/tag/1.4.0).
These are established features to preserve, not new roadmap tasks.

See [README.md](README.md) for implemented features, [ARCHITECTURE.md](ARCHITECTURE.md)
for design constraints, and [TESTING.md](TESTING.md) for the recorded test
matrix and known limitations.
