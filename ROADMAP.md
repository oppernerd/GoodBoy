# GoodBoy development roadmap

## Long-term design decisions

GoodBoy intentionally recreates the model-specific cartridge-entry state
without executing or requiring external boot firmware. Firmware-free
startup is a permanent project design choice. User-supplied boot ROM
execution is not a planned or deferred feature for any release; improve
the shared handoff using documented hardware references instead.

## 1.6.0 — cartridge coverage, deterministic workflows and fidelity

**Status:** In development. Baseline is the published [1.5.0
release](https://github.com/oppernerd/GoodBoy/releases/tag/1.5.0).
The order below reflects the current development plan; unfinished
features may be deferred if their evidence or test requirements are not met.
The source version remains 1.5.0 until the next release preparation.

### Targeted features, in order

| Priority | Feature | Scope and acceptance criteria |
| --- | --- | --- |
| 0 — complete | Local Mobile Adapter audit maintenance | Maintainer confirmed the full Windows regression passed after the harness-only fix. Reconcile the original protocol probe with the 1.5.0 hostname and explicit direct-mode endpoint contract. Retain strict rejection of malformed endpoints, IPv6 Mobile Adapter endpoints, invalid ports and disallowed IPv4 destinations. Preserve existing protocol, guest, worker, TCP/UDP, refused-connection and offline/attached RTC comparisons; the newer profile, packet, mail trace and interoperability audits complement rather than replace them. Keep harness sources under `harness/`, pinned references under `reference/`, and generated files under the selected output directory. Verify the complete audit on Windows; do not modify emulator behavior merely to satisfy stale assertions. |
| 1 — complete; Windows verified | TPP1 homebrew cartridge controller | TPP1 1.0 extended header validation, 16-bit ROM and 8-bit SRAM banking, battery persistence, week encoding of the existing shared day-based RTC (same 31-byte GBR and state layout) and optional rumble. Synthetic Linux/GCC audit includes the 1 GiB/2 MiB boundaries, latch/control behavior, RTC persistence, state/rewind and link isolation. The existing pinned regression and inactive timing comparisons remain exact. No writable flash or unspecified revisions. See [validation](TESTING.md#160-tpp1-cartridge-controller-development). |
| 2 — complete; Windows verified | Deterministic input recording and playback | Versioned offline `.gbmovie` archive with ROM/mapper/model/compatibility identity, initial guest state and shared RTC phase, ordered logical input changes at the existing guest-clock input boundary, and final guest-state verification. Playback isolates the original SRAM/RTC and pauses at EOF. Conflicting controls and live external inputs are excluded. Headless regression compares repeated playback, serialized state, per-frame PCM/LCD, guest clock counts and inactive quiet intervals. See [validation](TESTING.md#160-deterministic-input-movies-development). |
| 3 — in progress | Evidence-driven timing and peripheral refinement | Investigate the documented remaining DMG/CGB timer, LCD, bus and APU discrepancies and HuC3 custom alarm/tone, camera sensor response and optical receiver behavior. Camera exposure accounts for the native CGB cartridge clock rate at capture start (Windows verified); see [validation](TESTING.md#160-camera-exposure-refinement-development). HuC3 programmable alarm patterns now have a bounded, approximate decoder using the existing RTC alarm dispatch and speaker overlay (Windows verified); unsupported opcodes, unmeasured tempo and extended calendar rules remain deferred (see [validation](TESTING.md#160-huc3-programmable-tone-development)). The warmed CGB IR receiver accepts documented short pulses using the same lazy envelope, with the original cold-start and fade limits (Windows verified); see [validation](TESTING.md#160-infrared-receiver-refinement-development). Physical optical calibration remains deferred. The early-CGB cross-domain APU study preserves the measured square PWM-rise rules. A separate shared envelope-clock / CPU-read-aperture candidate models late PCM ripple bits on CH1/2/4 in double speed, with targeted generated-guest and cross-domain replay coverage; physical aperture validation remains pending. See [validation](TESTING.md#160-early-cgb-cross-domain-apu-timing-study). Shared CPU data-clock, divider and bus fanout study found no supported change to the early PWM rules; a separate CPU read-bus candidate makes STAT opcode/CB reads retain the same low pins as data reads (24 paired generated sweeps, physical validation pending). See [shared-signal study](TESTING.md#shared-signal-fanout-investigation-and-cpu-read-bus-candidate). The NRx2 stop-latch study found the generic early-CGB write differences occur while the latch is clear; a common receiver candidate corrects NR42's accidental DMG default with 36 generated guest cases and 12 stopped-envelope rewind/disk-state replays. Physical NR42 validation remains pending; see [write receiver study](TESTING.md#shared-nrx2-write-receiver-and-envelope-stop-latch-candidate). The precharge/direction-select study retains the existing observable timing, explicitly shares the AO22 gate truth table, and adds exhaustive settled-write and naturally held-tick guest coverage that distinguishes unsupported timing counterfactuals. No new SameSuite passes are claimed; see [propagation study](TESTING.md#nrx2-precharge-and-direction-selection-propagation-study). Prioritize further individual findings with trustworthy model-labelled measurements or a documented specification and a repeatable failing test. Separate analog calibration from verified digital behavior. Accept only narrowly supported fixes, with unchanged-model and inactive-path comparisons; no blanket revision overrides or reference regeneration to hide mismatches. |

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

- [ ] Original and extended Mobile Adapter audit suites reconciled and
  accepted; preserve existing reference and protocol coverage.
- [ ] All targeted features accepted or explicitly deferred; existing
  limitations and user-facing instructions updated.
- [ ] Full local regression audit and focused feature tests passed, with
  zero new unexpected hardware-reference regressions against 1.5.0.
  Preserve the 1,992-case pinned suite (including four known failures),
  28,009 endpoint comparisons, 30 quiet-path comparisons and model-specific
  reference selections with their original scopes.
- [ ] Native Windows smoke tests and representative Linux desktop tests;
  verify hardware selection, audio/video, input, persistence and packaging.
- [ ] Prepare source version 1.6.0 and release documentation.
- [ ] Windows x86, Windows x64 and Linux amd64 release-infrastructure
  verification passed on the actual release tag. Keep the infrastructure
  branch separate from production source.
- [ ] Review release notes, generated versions, package smoke tests and
  draft assets before manual publication.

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
for the full scopes and limitations. The newly reported legacy local audit
assertion is tracked above; it is separate from the passing release CI
suite and does not imply a failed emulator protocol transaction.

### 1.4.0

Game Boy Camera, SGB2 and extended controllers, MMM01, MBC6, TAMA5,
Nintendo Power GB Memory with automatic mapping, Mobile Adapter GB and
persistent configuration, and Game Genie/GameShark. See the
[1.4.0 release notes](https://github.com/oppernerd/GoodBoy/releases/tag/1.4.0).
These are established features to preserve, not new roadmap tasks.

See [README.md](README.md) for implemented features, [ARCHITECTURE.md](ARCHITECTURE.md)
for design constraints, and [TESTING.md](TESTING.md) for the recorded test
matrix and known limitations.
