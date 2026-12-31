# GoodBoy development roadmap

## Long-term design decisions

GoodBoy intentionally recreates the model-specific cartridge-entry state
without executing or requiring external boot firmware. Firmware-free
startup is a permanent project design choice. User-supplied boot ROM
execution is not a planned or deferred feature for any release; improve
the shared handoff using documented hardware references instead.

## 1.6.0 — cartridge coverage, deterministic workflows and fidelity

**Status:** Feature freeze / release preparation. The baseline was the
published [1.5.0 release](https://github.com/oppernerd/GoodBoy/releases/tag/1.5.0).
All included features and the final Windows regression run are accepted;
1.6.0 source version and documentation are prepared. Tagged release
builds, package checks and manual publication remain the release gate.

### Completed features

| Feature | Scope |
| --- | --- |
| Mobile Adapter audit maintenance | Reconciled the existing local protocol probe with hostname/direct-mode behavior while preserving its existing checks. |
| TPP1 1.0 cartridge controller | 16-bit ROM and 8-bit SRAM banking, battery persistence, week register encoding through the shared day-based RTC, and optional rumble; no writable flash. |
| Deterministic input movies | Offline `.gbmovie` recording/playback with model and ROM identity, initial guest state, shared RTC phase, ordered guest-clock input and final-state verification; original battery data is isolated during playback. |
| Peripheral fidelity | Camera capture-start speed normalization, bounded HuC3 programmable alarm patterns through shared RTC dispatch, and warmed CGB IR receiver short-pulse fidelity. Analog calibration and unmeasured tone behavior remain deferred. |
| Hardware timing | Shared APU/bus/envelope fixes and revision-specific PPU/STAT, sweep, monochrome and SGB boundary corrections accepted against the full model matrix. No blanket model bypasses or separate scheduler. Physical measurements and remaining analog behavior are still evidence-driven. |
| Regression classification | One primary post-rescore matrix including register, image, audio and numeric outcomes, with explicit model-specific negatives and exclusions. See [TESTING.md](TESTING.md#4-full-test-matrix). |
| Serial monitor | Standalone serial output in a bounded host-only window with clear/copy/auto-scroll; all existing device endpoints retain their routing and guest timing. |

### Optional research / later scope

- Game Boy Light: investigate display presentation and model-specific
  cartridge-entry evidence separately. A backlit palette alone is not
  a new CPU/timing model. Defer a distinct MGL model until independently
  reproducible hardware evidence warrants it.
- Reassess enhancements beyond the initial offline input movie only once
  deterministic state and clock semantics are established.
- Additional Mobile Adapter service interoperability and device refinements
  are evidence-driven. Use local replacement services and synthetic peers;
  do not rewrite application data or silently redirect traffic.

### Non-regression requirements

For every feature:

- Keep the clock-phase scheduler and certified quiet intervals shared;
  compare unchanged models and inactive feature paths against the latest
  accepted snapshot. A faster host or a new model must not weaken existing
  timing guarantees.
- Preserve the shared RTC architecture and wall-clock/guest-time policies,
  offline catch-up and battery persistence for MBC3/MBC30, HuC3 and TAMA5.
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
  feature is accepted. Add new model-labelled expectations based on
  evidence, not by weakening the existing reference checks.

### Release gate

- [x] Original and extended Mobile Adapter audits reconciled and accepted.
- [x] Targeted features accepted; further research explicitly deferred.
- [x] Full local reference matrix: 58,522 canonical cases, 51,986 positive
  results and 6,536 correct negatives; zero unexpected passes or failures.
  The final Windows regression run is maintainer-verified.
- [x] Serial-monitor snapshot: 10,608/10,608 exact Linux fixture results,
  36 paired quiet-span comparisons, and focused RTC, state, link and
  device checks passed.
- [x] Source version 1.6.0 and release documentation prepared.
- [ ] Verify the actual tagged Windows x86, Windows x64 and Linux amd64
  builds, regressions and package integrity on `release-infrastructure`.
- [ ] Review generated versions, native package smoke tests and draft
  assets before manual publication.

### Out of scope for 1.6.0

- Full Game Boy Advance or SNES emulation, including a complete SNES-side
  audio/code execution environment for Super Game Boy.
- Bundled commercial ROMs or built-in licensed border/art assets.
- Network or live-peripheral capture/replay in the initial input movie.
- A rewrite of the shared clock, RTC, serial, renderer or save-state
  architecture merely to accommodate a new feature.

## Published releases

### 1.5.0 — hardware fidelity and everyday usability

**Status:** Published. The maintainer confirmed Windows version 1.5.0,
local feature/regression verification and all three tagged GitHub
verification builds and regression suites. The released feature set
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
