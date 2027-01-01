# GoodBoy development roadmap

## Long-term design decisions

GoodBoy intentionally recreates the model-specific cartridge-entry state
without executing or requiring external boot firmware. Firmware-free
startup is a permanent project design choice. User-supplied boot ROM
execution is not a planned or deferred feature for any release; improve
the shared handoff using documented hardware references instead.

## 1.7.0 — desktop workflows and targeted hardware refinement

**Status:** Feature freeze / release preparation, following the published
[1.6.0 release](https://github.com/oppernerd/GoodBoy/releases/tag/1.6.0).
The disassembler bounds fix, save-state slot manager, per-ROM preferences,
debugger workflow refinements, VBlank quiet interval optimization,
Game Boy Light presentation, deterministic MBC7 motion movies, static
Camera input movies, Game Boy Printer protocol/timing refinements,
Mobile Adapter GB diagnostic interoperability and direct P2P support,
and HuC3 MCU/alarm interactions are complete and verified on Windows with
all regression tests passing. All 10,608 pinned fixture results and 120
paired quiet-path comparisons remain unchanged. Both MAGB-TestSuite P2P
tests pass without a replacement server. The planned feature work and
targeted peripheral refinements are complete. The source version and
release documentation are prepared for 1.7.0. Existing hardware models,
cartridge features and peripheral behavior are the baseline to preserve.
Tagged package builds and publication remain pending.

### Features, in order

| Priority | Feature | Scope and acceptance criteria |
| --- | --- | --- |
| 0 — complete | Disassembler bounds guarantee | Instruction lengths are constrained to the three-byte buffer before narrowing, and operand reads use only valid slots. Disassembly and reader behavior are unchanged for valid inputs, with bounds checks for malformed metadata. Verified on Windows with passing regression tests. |
| 1 — complete | Save-state slot manager | Nine-slot overview, occupancy, timestamps, read-only framebuffer previews and existing save/load operations. GBSA v2 uses a reserved tenth entry for timestamps only (72 bytes); previews derive from the validated guest payload, including compatible v1 states. The guest schema and RTC restore policy remain unchanged. Version 1 archives upgrade on save; pre-1.7 builds cannot read v2. Corrupted metadata cannot block intact guest loads. Verified on Windows, with passing regression tests and unchanged pinned CI and quiet-path results. |
| 2 — complete | Per-ROM preferences | Optional ROM-identity-based overrides for presentation, controls and hardware selection, with an explicit reset-to-global-defaults action. Model and compatibility changes apply only through the existing load/reset path; do not silently change RTC policy or battery data. Keep existing global configuration files valid. Verified on Windows with passing regression tests. |
| 3 — complete | Debugger workflow refinements | Named passive memory watches, explicit mapped-byte value search and refinement, and optional register or memory-byte predicates on address/bank breakpoints. Uses the existing side-effect-free debug peek and instruction dispatch; unavailable values never match. Host-only data, with unchanged execution restrictions. Existing local debugger audit extended with new core and worker checks; all 10,608 pinned fixture results and 72 quiet-path comparisons unchanged. Verified on Windows with passing regression tests. |
| 4 — complete | VBlank quiet interval optimization | Distinguish OAM scan, blank and drawing certificates, allowing earlier settled VBlank admission from dot 8 during LY 145–152. Preserve VBlank entry, the final scanline, line tails and HBlank timing. Across 25 model/mode/speed combinations, full PPU control evaluations in the interior VBlank scanlines fell from 118,828 to 22,828 over 150 frames per workload (640 fewer per frame). All 120 paired comparisons and 10,608 pinned fixtures were unchanged. Existing local audit extended with scalar-equivalence, register-write, DMA, boundary and restore checks. Verified on Windows with passing regression tests; shared scheduler, RTC and state format unchanged. |
| 5 — complete | Game Boy Light presentation | Optional blue-green monochrome palette through the existing global and per-ROM display preferences. Both upload paths, screenshots and monochrome slot previews use the selected palette; CGB compatibility, native CGB and SGB colors are unaffected. Preview data remains read-only and no additional thumbnail data or MGL hardware model is introduced. Verified on Windows with passing regression tests; 19 model/mode presentation checks, all 10,608 pinned fixtures and 120 quiet-path comparisons passed. |
| 6 — complete | Deterministic MBC7 motion movies | Record the exact encoded 16-bit X/Y source values at the existing guest input boundary, using the existing cartridge-controlled latch during playback and excluding live motion input. MBC7 movies use GBMOVIE v2 with four additional bytes per frame; digital-only movies retain the original v1 format. EEPROM behavior, session restoration, battery isolation, shared scheduler, RTC and guest-state schema are unchanged. All 28 existing and extended input movie audit cases (including 15 MBC7 cases), 10,608 pinned fixtures and 120 quiet-path comparisons passed. Verified on Windows with passing regression tests. |
| 7 — complete | Static Camera input movies | GBMOVIE v3 embeds one immutable normalized 128×112 luminance image (14,336 bytes) from an imported static source or the built-in test card. The source is locked during recording and playback, live webcam sources are rejected, and the original source and guest session are restored after playback. Existing capture timing, in-flight exposures, SRAM isolation, shared scheduler, RTC and guest-state schema are unchanged. Older v1 and v2 movies remain readable. All 45 input movie audit cases (including 17 Camera cases), four existing Camera timing tests, 10,608 pinned fixtures and 120 quiet-path comparisons passed. Verified on Windows with passing regression tests. |
| 8 — complete | Game Boy Printer protocol and timing | Guest-dot-based packet/idle timeouts, recovery, busy/INIT/BREAK behavior, post-print DATA rejection and print/feed duration estimates. The existing serial and frame boundaries drive the printer; there is no separate scheduler or host-wall-clock timing. Existing printer audit covers protocol, PNG pixels, lifecycle and exact RTC hardware state. Verified on Windows with passing regression tests. |
| 9 — complete | Mobile Adapter GB diagnostic interoperability | Accept master wait-byte ACK/footer framing and retain cached replies for checksum retries without repeating side effects. Include the socket ID in TCP DATA_END. Extend the existing Mobile Adapter audit with the supplied MAGB-TestSuite ROM and local loopback fixtures, covering session, EEPROM, Tamago Egg, Trainer Home and raw TCP. Small and big buffer tests also pass with the local REON fixtures. Verified on Windows with passing regression tests. |
| 10 — complete | Mobile Adapter GB direct P2P calls | Explicit outgoing and incoming IPv4 calls over TCP 1027, with optional replacement-server access for ISP services. P2P-only mode requires no replacement server or virtual ISP login. Support call status, bidirectional data, hangup and cancellation/restart within the existing Mobile Adapter state machine and frame polling. Both actual MAGB-TestSuite P2P ROM instances pass; the existing Mobile Adapter audit now runs 19 processes. RTC hardware-state comparisons for MBC3, HuC3 and TAMA5, all 10,608 pinned fixture results and 120 quiet-path comparisons remain exact. Verified on Windows with passing regression tests. Relay servers and Mobile IPv6 are not implemented. |
| 11 — complete | HuC3 MCU and alarm interactions | Preserve the remaining delay of supported programmed alarms when the MCU accepts a manual calendar adjustment, including forward/backward changes, midnight rollover and repeating-day flags. Preserve disabled entries, unknown extended formats, unterminated tables and unrepresentable ordinary alarm dates. The existing shared RTC, scheduler, alarm dispatch, save-state layout and rewind policy remain unchanged. Extend the existing HuC3 audit with calendar-adjustment and simultaneous command/alarm deadline checks. All seven HuC3 modes, 19 Mobile Adapter cases, 10,608 pinned fixtures and 120 quiet-path comparisons passed; verified on Windows with passing regression tests. Exact MCU firmware service timing remains unmeasured. |

No planned feature work remains. Next: confirm the new version on Windows,
tag the clean source and run the release verification and packaging
workflow. Further hardware refinements can be considered for 1.8.0.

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

- [x] Planned features are individually accepted or explicitly deferred.
- [x] Feature-freeze native Windows verification and full local regression
      suite passed against the established 58,522-case reference matrix.
- [x] Pinned feature-freeze fixtures and relevant RTC, quiet interval,
      state/rewind and link comparisons passed with no unintended changes.
- [x] Source version and release documentation prepared.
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
