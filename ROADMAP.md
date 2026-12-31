# GoodBoy development roadmap

## Long-term design decisions

GoodBoy intentionally recreates the model-specific cartridge-entry state
without executing or requiring external boot firmware. Firmware-free
startup is a permanent project design choice. User-supplied boot ROM
execution is not a planned or deferred feature for any release; improve
the shared handoff using documented hardware references instead.

## 1.5.0 — hardware fidelity and everyday usability

**Status:** In development. Development starts from the published [1.4.0
release](https://github.com/oppernerd/GoodBoy/releases/tag/1.4.0). The
items below are proposals in implementation order, not claims of support
or a promise that every stretch item will ship in 1.5.0.

1.4.0 introduced Game Boy Camera, SGB2 and extended controllers, MMM01,
MBC6, TAMA5, Nintendo Power GB Memory with automatic mapping, Mobile
Adapter GB with persistent configuration, and Game Genie/GameShark.
Those features are the baseline to preserve, not new roadmap tasks.

### Targeted features, in order

| Priority | Feature | Scope and acceptance criteria |
| --- | --- | --- |
| 1 — implemented; Windows regression passed | Game Boy Pocket (MGB) hardware selection | Explicit firmware-free MGB handoff, shared monochrome core, model-tagged state, and MGB-labelled startup/acceptance tests. Existing grayscale presentation is optional. Game Boy Light remains separate research; no distinct MGL timing model is claimed. |
| 2 — implemented; Windows regression passed | Original Super Game Boy (SGB1) model | Reuse the SGB2 command receiver, border compositor and controller protocol, with model-selected clock and pacing based on documented hardware behavior. Validate guest clocks, audio pitch/pacing, SGB transfers and multiplayer, the shared RTC's time policy, save states/rewind and compatible link behavior. NTSC only; original hardware has no cable socket. Keep the SGB2 and ordinary DMG/CGB paths unchanged. This is still command-level support, not a SNES emulator. |
| 3 — implemented; Windows regression passed | Game Boy Camera photo export | Read-only album viewer for a current cartridge snapshot or standalone raw SRAM file, selected native 128 × 112 PNG and contact sheet export. Synthetic checks cover decoding, album order, checksums, malformed inputs, file preservation and capture/state isolation. Native Windows regression passed; continue to use real Camera saves for visual smoke tests. |
| 3a — implemented; Windows regression passed | SGB1/SGB2 startup timing fidelity | Model the header-packet-dependent divider handoff and common SGB startup I/O without executing firmware. Both SGB models must pass both startup-divider references and the full SGB reference selection. Preserve oscillator rates, scheduler/quiet intervals, RTC, existing save-state layout, rewind and link behavior. |
| 4 — implemented; Windows regression passed | Debugger workflow improvements | Load optional user-provided RGBDS-style symbol files for named addresses and banks; add bounded, opt-in instruction trace export and breakpoint/watchpoint organization. Trace only observed execution, never read side-effectful guest registers to populate the UI. With tracing disabled, quiet-path counters, timing, audio/video and state hashes must remain unchanged; preserve all existing online debugging restrictions. |
| 5 — implemented; Windows validation pending | Mobile Adapter GB interoperability improvements | Hostname-based explicit redirection, opt-in direct IPv4 DNS and TCP/UDP, bounded asynchronous resolution, recoverable errors and payload-free serial/connection diagnostics. BGB and IR add hostname and IPv6 TCP endpoints without changing their wire formats. Synthetic loopback and serial rebind tests pass; repeat Mobile Trainer browsing/SMTP/POP3, Net de Get and Windows regression against the local replacement service before acceptance. No automatic direct fallback or application-data rewriting. |

### Stretch goals and research

- [ ] TPP1 homebrew cartridge controller — evaluate the published mapper
  specification and synthetic test coverage. If implemented, reuse the
  cartridge persistence, rumble and shared RTC facilities where applicable;
  do not introduce a second RTC scheduler.
- [ ] Deterministic input recording and playback — prototype an offline,
  ROM- and model-identified input movie with reproducible guest-clock
  events. Define the handling of RTC, live sensor/camera input, cheats,
  states and rewind before enabling replay. External link/network
  sessions are out of scope for the initial format.
- [ ] Evidence-driven peripheral refinement — investigate HuC3 custom
  alarm/tone handling, camera sensor response and optical receiver behavior
  only when suitable hardware or documented reference measurements are
  available. Distinguish calibration from verified digital behavior.
- [ ] Hardware reference research — retain the raw known discrepancies
  documented in [TESTING.md](TESTING.md); obtain model-labelled evidence
  for remaining DMG/CGB bus, LCD, timer and APU differences rather than
  forcing an existing hardware model to match another model's oracle.

Stretch work is optional. Reassessment at feature freeze determines
whether it belongs in 1.5.0 or a later cycle.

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
  record native Windows verification. Run the full pinned fixture suite
  and relevant RTC/quiet-path/state/rewind/link comparisons before each
  feature is accepted. Add new model-labelled expectations based on
  evidence, not by weakening the existing reference checks.

### Release gate

- [ ] All targeted features accepted or explicitly deferred; existing
  documented limitations and user-facing instructions updated.
- [ ] Full local regression audit and focused feature tests passed, with
  no new unexpected hardware-reference regressions. Use the 1.4.0
  accepted baseline (1,992 pinned fixture cases, including four known
  failures); retain any historical test counts with their original scope.
- [ ] Native Windows smoke tests and representative Linux desktop tests;
  check hardware selection, audio/video, input, persistence and packaging.
- [ ] Windows x86, Windows x64 and Linux amd64 release-infrastructure
  verification passed on the actual release tag. Keep the infrastructure
  branch separate from production source.
- [ ] Release notes, version number, packaged-binary checks, and draft
  assets reviewed before publication. Do not bump the build version or
  create the 1.5.0 tag until feature freeze and release preparation.

### Out of scope for 1.5.0

- Full Game Boy Advance or SNES emulation, including a complete SNES-side
  audio/code execution environment for Super Game Boy.
- Bundled commercial ROMs or built-in licensed border/art assets. Users
  supply their own cartridge dumps and other private data.
- A rewrite of the shared clock, RTC, serial, renderer or save-state
  architecture merely to accommodate a new feature.

See [README.md](README.md) for implemented features, [ARCHITECTURE.md](ARCHITECTURE.md)
for design constraints, and [TESTING.md](TESTING.md) for the recorded test
matrix and known limitations.
