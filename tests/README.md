# Automated ROM regression tests

The optional CMake target `GoodBoyRegression` runs the production CPU, bus,
PPU, APU, timer and cartridge code, with real host pacing bypassed using
the existing frame-step delivery gate. It runs one ROM per process with
SDL's dummy audio backend and a private temporary directory. It does not
read the user's settings, battery files or boot ROMs or open a link peer.
The regular GoodBoy executable and its guest optimization paths are
unchanged. This is not a GUI, live audio, RTC persistence or BGB test.

## Release workflow

Keep this branch permanently separate from `master`. Never merge it into
`master`, and do not merge or cherry-pick its infrastructure files into
the production source. This branch contains no production tree. The workflow checks out the
existing source tag at its resolved commit in a separate directory, and uses
the scripts and fixtures from this branch.

First bump the CMake version on `master`, push that commit, and tag and
push the intended clean source revision. For example, on Windows or Linux:

```sh
git switch master
git push origin master
git tag -a 1.2.0 -m "GoodBoy 1.2.0"
git push origin 1.2.0
git switch release-infrastructure
git pull --ff-only origin release-infrastructure
git commit --allow-empty -m "Release 1.2.0"
git push origin release-infrastructure
git switch master
```

If the tag already exists remotely, do not recreate or move it. Replace
`1.2.0` with the actual version (an existing `v1.2.0` tag also works).
A push with the head commit subject `Release X.Y.Z` (or
`Release vX.Y.Z`) starts the native build jobs and enables attachment.
`Verify release X.Y.Z` (or `Verify release vX.Y.Z`) also starts the native
build jobs, but enables only read-only verification of the assembled
artifacts. Ordinary pushes to this branch show skipped jobs; pushes to
clean `master` and its tags have no workflow at all.

The first job verifies the tag identifies an ancestor of the current
`master` head, that its source contains neither the infrastructure
directories nor a mismatched CMake version, and pins its commit SHA for
every subsequent checkout. The three jobs build Windows x86 (Win32),
Windows x64 and Linux amd64 (Ubuntu 24.04), execute the same 10,478
ROM/model cases and package the exact selected source. No CMake, source
or test fixtures are copied back to `master`.

All three jobs must succeed before release attachment. This job verifies
the three packages and their SHA-256 files, rechecks the tag against the
built commit, and attaches only the three binary packages to the corresponding
GitHub release. The checksum files remain in the workflow artifacts for
internal verification; GitHub displays the published assets' SHA-256
digests. If the release does not exist, it creates a **draft** for
manual review and publication. The release lookup uses a bounded wait after draft
creation to account for delayed visibility in GitHub's release listing.
Existing release notes and assets are preserved;
conflicting asset names are an error rather than silently overwritten.
An interrupted upload can be retried using the same workflow run's
artifacts. A fresh rebuild is not guaranteed to be byte-identical.

### Optional personal release token

The release attachment step can use a maintainer's personal GitHub
identity rather than the built-in GitHub Actions token. This affects the
author of newly created drafts; existing release authors are not changed.

1. In GitHub account settings, open **Developer settings → Personal access
   tokens → Fine-grained tokens** and generate a token with an expiration.
2. Select the GoodBoy repository owner, restrict **Repository access** to
   the GoodBoy repository, and grant **Contents: Read and write** under
   repository permissions. No additional write permissions are needed for
   this workflow, which uses an existing tag on the clean production tree.
3. In the GoodBoy repository, open **Settings → Secrets and variables →
   Actions**, create a repository secret named `GOODBOY_RELEASE_TOKEN` and
   enter the generated token as its value. Do not commit or log the token.

The workflow uses the secret only as `GH_TOKEN` for release attachment and the
explicit authentication-only diagnostic step. If the secret is absent, the
built-in `github.token` is used. An
expired or unauthorized personal token causes the attachment step to fail
rather than silently publishing under another identity. Rotate the secret
or remove it to restore the default. Checkout, build, test and
verification-only jobs never receive the personal token; the normal
read-only verification request still cannot modify a published release.

The release attachment step logs its authentication source and the account
name returned by GitHub's authenticated-user API for a personal token. A
missing or unavailable secret produces an explicit workflow warning before
using `github-actions[bot]` (the installation token cannot query `/user`).
If the configured personal token cannot identify a user, attachment stops
before changing a release; it does not switch tokens. Token values and raw
authentication responses are not logged. The step also reports the final
release author and warns if that differs from the authentication identity.
Reusing a draft created by another account does not change its author.

### Authentication-only diagnostic

To verify token selection and the authenticated GitHub account without
compiling, running ROM tests, or interacting with a draft release, run:

```sh
git switch release-infrastructure
git pull --ff-only origin release-infrastructure
git commit --allow-empty -m "Diagnose release authentication"
git push origin release-infrastructure
```

Only the **Diagnose release authentication (read-only)** job runs on one
Ubuntu runner. It checks out this exact infrastructure revision and calls
the same identity diagnostic and token selector used by the attachment job.
A personal token performs only an authenticated-user API read. An absent
secret produces the normal bot-fallback warning; an invalid personal token
fails without falling back. This checks identity, not release write
permission or an existing draft's author. No production source, build
artifacts, tags, or releases are read or modified by this job.

### Verify an existing release without publishing

Use an existing tag (for example 1.3.0) without creating or moving it:

```sh
git switch release-infrastructure
git pull --ff-only origin release-infrastructure
git commit --allow-empty -m "Verify release 1.3.0"
git push origin release-infrastructure
git switch master
```

All three native builds, the ROM regression gate and packaging run normally.
The final read-only job downloads the three packages, verifies their names
and SHA-256 files, and checks the selected source commit and version. The
release attachment job is skipped; no draft, notes, tags or published assets
are created, changed or compared with the new builds. Download the packages
from the Actions run, not the Releases page. A verification request is
rejected by the publishing path even if called directly.

The full hardware-reference audit and native interoperability verification
remain separate pre-release checks; see [TESTING.md on master](https://github.com/oppernerd/GoodBoy/blob/master/TESTING.md).
Use the Actions page to review the individual regression reports.
Since GitHub resolves workflows from the event's source ref, a tag on
clean `master` cannot trigger a workflow that exists only on this branch.
The explicit empty release-request commit provides the isolated trigger.

## Run locally

Requires CMake 3.19+, Python 3 and the usual GoodBoy dependencies.
From a checkout of this infrastructure branch, use a separate worktree
or checkout of the production source. For example (POSIX shell):

```sh
git worktree add --detach ../GoodBoy-source master
cmake -S ../GoodBoy-source -B build -DCMAKE_PROJECT_GoodBoy_INCLUDE="$PWD/tests/regression.cmake"
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

The CMake hook belongs to the infrastructure branch; it adds the test
target after the normal GoodBoy targets are declared, without editing
the source checkout. Normal builds of `master` do not need Python and
do not build the test executable. All production files are taken from the
separate source checkout; this branch is not a standalone CMake project.

The test writes `build/regression-results.json`, with individual ROM/model
verdicts. For a direct run, use `python3 tests/run_regression.py
build/GoodBoyRegression` (on Visual Studio, use
`build/Release/GoodBoyRegression.exe`). Use `--jobs N` to change the number
of concurrent fresh processes and `--output FILE` to choose a report path.
Release helper tests can be run without GitHub credentials:

```sh
python3 -m unittest discover -s .github/scripts -p 'test_*.py'
```

## Pinned fixtures

`fixtures/roms.zip` contains 806 small redistributable test ROMs from
the local 1.1.0 audit inputs. Each file has an exact SHA-256 identity,
bounded guest-dot budget, result protocol and explicit expected verdict for all 13 hardware revisions
 in `fixtures/manifest.json`. The archive contains the license
notices as well; the same texts are present beside it for review. These
are test fixtures, not a distribution of commercial games or boot ROMs.
No network ROM download or assembler is needed for routine CI.

| Suite | ROMs | ROM/model cases | Source |
| --- | ---: | ---: | --- |
| [GBMicrotest](https://github.com/aappleby/GBMicrotest) | 482 | 6,266 | Source-built at `463eb6bc0fe31d61781ef63060ad6d74090c0255`, WLA-DX 10.9a |
| [Mooneye](https://github.com/Gekkio/mooneye-test-suite) | 147 | 1,911 | Compiled upstream snapshot `mts-20211031-1956-1ae00bf`; the complete pinned v7 MGB/SGB boot and acceptance reference selection, deduplicated by ROM hash |
| [SameSuite](https://github.com/LIJI32/SameSuite) | 148 | 1,924 | Unmodified RGBDS 1.0.4 builds and pinned v7 originals (all 70 APU ROMs of each build), plus SGB controller tests |
| [AGE test ROMs](https://github.com/c-sp/age-test-roms) | 29 | 377 | Source-built, RGBDS 1.0.4 |
| **Total** | **806** | **10,478** | |

The original source/compiled archive SHA-256 identities are:

- GBMicrotest: `8edb0bc7defa02219fba83dc1bba8d278c2b1d4bf4895dddd0a2519fd627d427`.
- Mooneye: `ddcaeec97bdb5da4ab8716ed749ae1101a22d93ec667ca6f9e0c9b0a139e891d`.
- SameSuite: `366f2447a62c113ecb58c862e9c869ce3d11fbe84b2682cc2e8e6cafe1cb8648`.
- AGE: `6958960f0129c8dcad828fb289f4769991f144ca60b75f3ff5cc168fbdf8b407`.

GBMicrotest uses its HRAM result bytes (FF80–FF82). Mooneye, SameSuite
and AGE use the documented Fibonacci-register / LD B,B completion
protocol. The manifest selects automatically scorable GBMicrotest tests,
Mooneye acceptance/mapper cases with known applicable models, and
the complete SameSuite APU selections (including nonpassing cases) and
model-labelled AGE selections. Manual tests, the separate GBMicrotest
sprite oracle, unsupported hardware, nonselected non-APU source-built SameSuite
cases and visual/audio-reference tests remain part of the wider offline
audit rather than being asserted as CI passes.

The two documented GBMicrotest oracle differences
(`halt_op_dupe_delay`, `stat_write_glitch_l154_d`) are expected failures on
DMG-B and DMG-C, with their actual and expected bytes pinned. All four
are reported separately. Every fixture executes on DMG-0/A/B/C,
CGB-0/A/B/C/D/E, SGB2, MGB and SGB1, even if its model selector excludes
that revision. A documented negative that passes is XPASS and fails CI.
A positive that fails or does not finish also fails CI. Unknown means no
model-specific hardware oracle is established; its captured raw verdict
and result bytes remain pinned for drift detection, not correctness.
Negative timeout/crash is reported separately from a completed expected
failure; a change from its pinned baseline fails CI. Host/runner errors
always fail. No reference is refreshed automatically.
The primary driver captures 512 bytes of WRAM during each of the 1,820 APU
executions, in the same process as its register result. Both original v7
and source-built test variants run across all 13 models. The 420 original
CGB embedded result-array checks are part of the manifest and are not an
optional audit. All selected MGB/SGB reference ROMs are included in the
main fixture archive. The CGB-D warm-retrigger correction resolves the
two `channel_1_sweep_restart_2` XPASS cases: their captured register/WRAM
observations now record completed expected failures, with both hardware
expectations and the original embedded oracle unchanged. Other strict
failures remain (33 XPASS and 18 failed applicable cases, including modern
RGBDS DIV tests); do not publish by simply changing hardware expectations.
Fixture updates should preserve the original licenses, record
the upstream source/compiled revision and toolchain, and review the
hardware-model selections and verdict changes individually.

See [TESTING.md on master](https://github.com/oppernerd/GoodBoy/blob/master/TESTING.md) for the full hardware-reference matrix and
pre-release audit requirements. These distributed fixtures alone do not
establish hardware accuracy.
