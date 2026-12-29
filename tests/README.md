# Automated ROM regression tests

The optional CMake target `GoodBoyRegression` runs the production CPU, bus,
PPU, APU, timer and cartridge code, with real host pacing bypassed using
the existing frame-step delivery gate. It runs one ROM per process with
SDL's dummy audio backend and a private temporary directory. It does not
read the user's settings, battery files or boot ROMs or open a link peer.
The regular GoodBoy executable and its guest optimization paths are
unchanged. This is not a GUI, live audio, RTC persistence or BGB test.

## Run locally

Requires Python 3 as well as the usual GoodBoy dependencies:

```sh
cmake -S . -B build -DGOODBOY_BUILD_TESTS=ON
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

The test writes `build/regression-results.json`, with individual ROM/model
verdicts. For a direct run, use `python3 tests/run_regression.py
build/GoodBoyRegression` (on Visual Studio, use
`build/Release/GoodBoyRegression.exe`). Use `--jobs N` to change the number
of concurrent fresh processes and `--output FILE` to choose a report path.
Normal builds do not need Python and do not build the test executable.

## Pinned fixtures

`fixtures/roms.zip` contains 656 small redistributable test ROMs from
the local 1.1.0 audit inputs. Each file has an exact SHA-256 identity,
bounded guest-dot budget, result protocol and explicit hardware revision
selection in `fixtures/manifest.json`. The archive contains the license
notices as well; the same texts are present beside it for review. These
are test fixtures, not a distribution of commercial games or boot ROMs.
No network ROM download or assembler is needed for routine CI.

| Suite | ROMs | ROM/model cases | Source |
| --- | ---: | ---: | --- |
| [GBMicrotest](https://github.com/aappleby/GBMicrotest) | 482 | 964 | Source-built at `463eb6bc0fe31d61781ef63060ad6d74090c0255`, WLA-DX 10.9a |
| [Mooneye](https://github.com/Gekkio/mooneye-test-suite) | 76 | 651 | Compiled upstream snapshot `mts-20211031-1956-1ae00bf` |
| [SameSuite](https://github.com/LIJI32/SameSuite) | 69 | 320 | Source-built, unmodified RGBDS 1.0.4 |
| [AGE test ROMs](https://github.com/c-sp/age-test-roms) | 29 | 57 | Source-built, RGBDS 1.0.4 |
| **Total** | **656** | **1,992** | |

The original source/compiled archive SHA-256 identities are:

- GBMicrotest: `8edb0bc7defa02219fba83dc1bba8d278c2b1d4bf4895dddd0a2519fd627d427`.
- Mooneye: `ddcaeec97bdb5da4ab8716ed749ae1101a22d93ec667ca6f9e0c9b0a139e891d`.
- SameSuite: `366f2447a62c113ecb58c862e9c869ce3d11fbe84b2682cc2e8e6cafe1cb8648`.
- AGE: `6958960f0129c8dcad828fb289f4769991f144ca60b75f3ff5cc168fbdf8b407`.

GBMicrotest uses its HRAM result bytes (FF80–FF82). Mooneye, SameSuite
and AGE use the documented Fibonacci-register / LD B,B completion
protocol. The manifest selects automatically scorable GBMicrotest tests,
Mooneye acceptance/mapper cases with known applicable models, and
previously passing register cases from the rebuilt SameSuite and
model-labelled AGE selections. Manual tests, the separate GBMicrotest
sprite oracle, unsupported hardware, nonselected source-built SameSuite
cases and visual/audio-reference tests remain part of the wider offline
audit rather than being asserted as CI passes.

The two documented GBMicrotest oracle differences
(`halt_op_dupe_delay`, `stat_write_glitch_l154_d`) are expected failures on
DMG-B and DMG-C, with their actual and expected bytes pinned. All four
are reported separately; any changed failure bytes, new failure, timeout,
crash or unexpected pass fails CI. An unexpected pass is useful evidence,
but updating an oracle requires deliberate review, not automatic
acceptance. Fixture updates should preserve the original licenses, record
the upstream source/compiled revision and toolchain, and review the
hardware-model selections and verdict changes individually.

See [TESTING.md](../TESTING.md) for the full hardware-reference matrix and
pre-release audit requirements. These distributed fixtures alone do not
establish hardware accuracy.
