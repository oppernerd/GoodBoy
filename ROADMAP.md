# GoodBoy development roadmap

## 1.5.0 — hardware fidelity and everyday usability

**Status:** Planned. Development starts from the published [1.4.0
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
| 1 — next | Game Boy Pocket (MGB) hardware selection | Establish revision-specific cartridge-entry state and timing from hardware references; add an explicit model using the shared monochrome core, not a second CPU/PPU implementation. Investigate Game Boy Light separately and add a display preset if appropriate; do not claim a distinct MGL timing model without evidence. Validate boot-state, model-specific ROM tests, legacy DMG/CGB behavior, reset, state restore and link transfers. |
| 2 | Optional boot ROM execution | Allow users to select their own compatible DMG-family or CGB firmware dumps. Emulate the boot mapping and handoff, including firmware disable and model-specific initialization. Preserve the existing firmware-free fast boot as the default. Test reset, firmware identity/validation, boot-time state restoration and the existing CGB compatibility-palette path. No firmware or copyrighted boot assets will be distributed with GoodBoy. |
| 3 | Original Super Game Boy (SGB1) model | Reuse the SGB2 command receiver, border compositor and controller protocol, with model-selected clock and pacing based on documented hardware behavior. Validate guest clocks, audio pitch/pacing, SGB transfers and multiplayer, the shared RTC's time policy, save states/rewind and compatible link behavior. Keep the SGB2 and ordinary DMG/CGB paths unchanged. This is still command-level support, not a SNES emulator. |
| 4 | Game Boy Camera photo export | Add a read-only album viewer and PNG export of selected saved photographs (optionally a contact sheet), working directly with the user's existing Camera/Pocket Camera save data. Verify image decoding and album slot selection against synthetic fixtures and user-provided saves; leave the original save, active capture state, RTC and virtual printer behavior unchanged. |
| 5 | Debugger workflow improvements | Load optional user-provided RGBDS-style symbol files for named addresses and banks; add bounded, opt-in instruction trace export and breakpoint/watchpoint organization. Trace only observed execution, never read side-effectful guest registers to populate the UI. With tracing disabled, quiet-path counters, timing, audio/video and state hashes must remain unchanged; preserve all existing online debugging restrictions. |
| 6 | Mobile Adapter GB interoperability improvements | Evaluate DNS/hostname resolution for compatible replacement services, opt-in diagnostics and graceful handling of invalid or unavailable server responses. Keep the existing explicit server-redirection mode and local REON behavior. Exercise synthetic network peers, Mobile Trainer browsing/SMTP/POP3, Net de Get catalogue access, reset/EEPROM persistence, and normal BGB/printer/IR device exclusion. Do not silently redirect to public services or rewrite application data. |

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
  ROMs, firmware dumps or mapping files.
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
- Bundled commercial ROMs, proprietary boot firmware or built-in licensed
  border/art assets. Users supply their own dumps and other private data.
- A rewrite of the shared clock, RTC, serial, renderer or save-state
  architecture merely to accommodate a new feature.

See [README.md](README.md) for implemented features, [ARCHITECTURE.md](ARCHITECTURE.md)
for design constraints, and [TESTING.md](TESTING.md) for the recorded test
matrix and known limitations.
