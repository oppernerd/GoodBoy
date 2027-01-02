# GoodBoy development roadmap

## Long-term design decisions

GoodBoy intentionally recreates the model-specific cartridge-entry state
without executing or requiring external boot firmware. Firmware-free
startup is a permanent project design choice. User-supplied boot ROM
execution is not a planned or deferred feature for any release; improve
the shared handoff using documented hardware references instead.

## 1.8.0 — game management, reproducible workflows and hardware fidelity

**Status:** Feature freeze verified; 1.8.0 release preparation, following the published
[1.7.0 release](https://github.com/oppernerd/GoodBoy/releases/tag/1.7.0).
Native Windows verification, the full local audit and all three tagged
GitHub builds and regression suites passed for 1.7.0. Its accepted
hardware behavior, workflows and reference matrices form the baseline
for 1.8.0. Source version and release documentation now target 1.8.0;
versioned Windows verification, tagging and package publication remain pending.
The local ROM library and battery-save backup and restore have passed
native Windows verification and the full local audit. Input movie inspection
has also passed native Windows verification and all 45 existing movie audit
modes. Debugger memory snapshots and comparison have also passed native
Windows verification and the full local audit. SGB1/SGB2 transfer and
command fidelity improvements have also passed native Windows verification
and all 17 existing SGB audit modes. A retail cartridge exposed a regression
in the transfer capture latency: Momotarou Collection 2 displayed a black
screen on both SGB models. The capture boundary has been corrected and
the collection verified on Windows on both SGB1 and SGB2. The existing
SGB audit now covers consecutive transfers with changing source data;
the full local regression suite passed. The MBC7 EEPROM, Game Boy Camera
sensor, TAMA5 MCU/RTC and HuC3 timing refinements have also passed native
Windows verification and the full local audit. The targeted peripheral
review is complete. All 7 existing HuC3 audit modes and 45 existing movie
audit modes passed. All 10,608 pinned fixture results and 120 quiet-path
comparisons remain identical to the accepted baseline. The performance
investigation is complete; further optimizations are deferred because
the aggregate gains were modest and individual gameplay results varied.
No experimental performance changes were adopted. The additional Mobile
Adapter pre-attachment feature has passed native Windows verification
and the full local audit, including compatibility checks across all 13
hardware models. All 19 Mobile Adapter and 10 EEPROM audit runs passed;
the pinned fixture and quiet-path results remain unchanged. All planned
features are accepted or explicitly deferred. Feature-freeze verification
is complete; confirm the versioned Windows build, then tag the accepted
source and run the release workflow.

### Features, in order

| Priority | Feature | Scope and acceptance criteria |
| --- | --- | --- |
| 1 — complete | Local ROM library | Recursive indexing of user-selected ROM folders, title/filename search, hardware filters, identity-based last-played history and normal-loader launch. Read-only background scanning retains independent save paths for duplicates, handles moved files and skips invalid headers. Folder and history settings use the existing configuration. Verified on Windows with the full local audit; pinned fixture results and quiet-path comparisons unchanged. |
| 2 — complete | Battery-save backup and restore | Provide a window for explicit backups of a game's battery-backed SRAM/EEPROM, shared RTC records and applicable writable-flash sidecars. Preserve genuine GB Memory maps as read-only identity information; never overwrite a ROM or map. Keep backups separate from live data and save-state slots. Validate identity, mapper and required file set before restoration; restore only with the affected cartridge unloaded, reject aliases of active sidecars and retain a backup of the replaced files. Use existing cartridge persistence and RTC loaders rather than introducing a new runtime storage or clock path. Verified round trips, missing/corrupt files, failed restores and RTC catch-up across clocked mappers on Windows and in the full local audit. |
| 3 — complete | Input movie inspection | Inspect existing GBMOVIE v1–v3 files without starting playback: ROM/model identity, duration in guest frames, input changes, controller masks, MBC7 samples, embedded static Camera source and verification availability. Distinguish structural validation from final-state verification, which requires actual playback. The existing deterministic recording/playback path, battery isolation and supported formats remain unchanged. Verified on Windows; all 45 existing movie audit modes passed, with pinned fixture results and quiet-path comparisons unchanged. |
| 4 — complete | Debugger memory snapshots and comparison | Capture two immutable host-side snapshots of mapped memory ranges or physical backing banks through the existing passive debugger interface. Compare values, availability and effective banks, inspect either capture independently and export to text. No guest bus reads, new watchpoint or scheduling path. Verified on Windows with the full local audit; the existing debugger core and worker checks cover bank boundaries, unavailable data, mapper mirrors and side-effect-free inspection. Pinned fixture results and quiet-path comparisons unchanged. |
| 5 — complete | Super Game Boy transfer and command fidelity | Correct JOYP packet reception and multiplayer counter independence, capture the next complete LCD raster after the command-frame boundary, load border palettes 4–6 and distinguish freeze from display-only masks. Transfers use the existing LCD frame hook and shade raster, not individual SNES-side DMA timing. The five-frame software hold interval must not be used as capture latency; correcting that regression restored Momotarou Collection 2 on both SGB models. Verified on Windows with the full local audit; all 17 SGB modes passed, including maximum-length packets, consecutive transfers with changing LCD data, pending-transfer state/rewind and scalar replay. Startup timing, pinned fixture results and quiet-path comparisons unchanged. |
| 6 — complete | Targeted peripheral fidelity | MBC7 serial EEPROM command, write-cycle and persistence refinements; Game Boy Camera sensor processing and capture checks; TAMA5 atomic minute/hour read latches, invalidated by shared RTC carries; and HuC3 crystal-aligned MCU command deadlines, speaker duration and pitch corrected for SGB1's faster console clock. Preserve compatible save states, the shared RTC, scheduler and alarm dispatch. All four refinements verified on Windows with the full local audit. All 7 HuC3 audit modes passed, including simultaneous alarms, previous active-tone state restoration and crystal-edge boundaries; pinned fixture results and quiet-path comparisons unchanged. Exact MCU firmware service timing, extended alarm repetition encoding, alarm priority and firmware tone tempo remain unverified and are deferred pending hardware evidence. |
| 7 — investigated; deferred | Evidence-driven performance refinements | Benchmarked 8,300 frames of recorded gameplay across eight monochrome and CGB workloads, including native CGB double speed, against the accepted HuC3 snapshot. Removing redundant certificate checks and combining aligned clock advancement produced modest overall gains (2.21% elapsed-time throughput; 3.15% process-CPU-time throughput on confirmation), with inconsistent individual results despite matching gameplay state hashes. The experimental changes were not adopted. Further performance work is deferred; the shared scheduler, existing quiet intervals and reference matrices remain unchanged. |
| 8 — complete | Mobile Adapter pre-attachment | Allow the adapter to be attached before loading a ROM. A native CGB cartridge sees the adapter from startup using the existing serial initialization path. Automatically detach before entering incompatible hardware or compatibility modes, retain attachment on failed ROM loads, preserve the existing disconnect-on-close and compatible reset behavior, and safely detach and flush EEPROM on exit without a loaded cartridge. Existing link exclusions, shared scheduler, RTC and save-state formats remain unchanged. Verified on Windows with the full local audit, including all 13 models and saved per-ROM hardware overrides. |

The order is provisional; individual hardware corrections will be scoped
according to evidence before implementation. New features are initially
unverified, and must meet the acceptance criteria and pass the existing
regression workflow before being marked complete.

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
      suite passed against the established reference matrix.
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
