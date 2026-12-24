# Runtime hardware selection (CGB development branch)

Apply this update to the preceding CGB clock-foundation revision.
The patch is relative to that revision; the zip also contains the changed
and new files. Regular main/DMG branch source is not modified.

The CMake file returns to a single GoodBoy target with no experimental
compile definitions or CGB-specific configuration switches. Keep your
existing separate branch build directories. CMake may automatically
regenerate the CGB branch solution following this one source update.

## Command line

    GoodBoy -rom game.gb
    GoodBoy -rom game.gb -model dmg
    GoodBoy -rom game.gbc -model cgb
    GoodBoy -rom game.gbc -model auto
    GoodBoy -model cgb

Omission equals auto. ROM selection happens after the ROM is validated,
before starting the emulation worker, for both direct launch and picker.
The bit-7 CGB capability flag at 0x0143 selects CGB for automatic mode
(including the standard 0x80 and 0xC0 values), otherwise DMG. An explicit
selection overrides the header. DMG forced on a CGB-only ROM is allowed
for diagnostics; correct execution is not promised.

Physical hardware and CGB-native capability mode are distinct. A DMG-only
ROM forced onto CGB selects the CGB hardware scheduler and compatibility
mode (KEY1 is inaccessible, no DMG OAM bug). Its post-boot registers are
provisional. CGB hardware remains incomplete: colour rendering, banking,
HDMA, accurate CGB peripheral phase and bus timing are future work.

The original DMG BGB scheme is unchanged. CGB link options are explicitly
rejected rather than silently ignored because double-speed wire/link
semantics are not yet implemented. Use an explicit DMG model for a DMG
link session with a dual-mode cartridge.

## Implementation and verification

- Model dispatch happens at the existing CPU advancement windows, not
  within each ordinary DMG peripheral tick. The CGB scalar window is
  kept out of the hot DMG function. clock_phase.h, peripheral_clock.h,
  host pacing/stretching code and BGB link implementation are unchanged.
- The already-existing CPU inactive state handles the CGB speed-switch
  hold (state 3); no CGB hold check is added to running CPU instructions.
  Serial divider selection is retained on SC writes.
- Full DMG regression: 2,567/2,567 verdict/frame/PCM/hardware state matches,
  using explicit DMG because some dual-mode ROMs are in this DMG suite.
- CGB speed-switch diagnostics: all 296 result CSV rows byte-identical to
  the separate CGB executable's results. CGB clock-domain unit tests pass.
- Native Linux Release build passes. 16 actual executable CLI tests pass
  (all 12 combinations of flags and model requests; invalid, missing and
  duplicate options; unsupported CGB link options rejected).
- Seven games, 12 paired 600-frame CPU-time trials per game, 84 pairs:
  geometric mean of per-game median paired speed ratios 0.97335. All
  frame/memory/audio-byte/PC results matched. Approximately 2.7% lower
  measured throughput on this host compared with the dedicated DMG
  benchmark binary. Individual trials were noisy. Unlike the preceding
  separate-target approach, byte-identical DMG code cannot be claimed;
  runtime selection and common hardware paths have a measurable or
  potentially measurable cost. The dedicated DMG repository branch is
  unchanged. Windows compilation was not tested.

## Diagnostics

Use a C++20 compiler and SDL3 headers on Linux:

    bash cgb-tests/build-model-diagnostics.sh . /path/to/SDL3/include
    python3 cgb-tests/speed-tests.py --rom-root /path/to/gambatte/test/hwtests --runner cgb-tests/build/runner --out cgb-results
    python3 cgb-tests/model-selection.py build/GoodBoy

The CGB tests still use numeric A at lprint_a and a PCM variability proxy
for audio; HDMA matches are incidental, not validated support.
The archive includes an independently constructed synthetic diagnostic
ROM only; it does not redistribute commercial or third-party test ROMs.
