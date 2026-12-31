# GoodBoy release infrastructure

This branch contains only the release workflow, packaging helpers, automated
ROM regression harness and licensed test fixtures. The emulator's production
source, assets, configuration and user documentation live on
[master](https://github.com/oppernerd/goodboy/tree/master) and its release tags.

## How releases work

1. On master, commit the version bump, push the intended source revision and
   create and push its matching version tag.
2. On release-infrastructure, push an empty commit with the subject
   `Release X.Y.Z`, where `X.Y.Z` is the existing tag (or use `Release vX.Y.Z`
   for a tagged version with a v prefix).
3. The workflow resolves the tag to a clean master commit, checks the CMake
   version, and checks out that exact source separately from the infrastructure.
4. Windows x86, Windows x64 and Linux amd64 builds must all pass the pinned
   10,478-case ROM regression suite before the packages are attached to a draft
   or existing release. Review and publish the draft manually.

By default, the attachment step authenticates as GitHub Actions. To have
new drafts created under the maintainer's account, optionally configure
the repository Actions secret `GOODBOY_RELEASE_TOKEN` with a fine-grained
personal access token. See [token setup](tests/README.md#optional-personal-release-token).
The built-in token remains the fallback when the secret is not set. The
attachment job warns when it falls back, reports the authenticated identity
when using a personal token, and reports the resulting release's author.
To check the same token selection without building anything, push an empty
commit titled `Diagnose release authentication` on this branch. Only a
read-only identity probe runs; no source checkout, builds, tags, or releases
are needed. See [authentication diagnostics](tests/README.md#authentication-only-diagnostic).

To exercise the full workflow against an existing tag without changing its
release, push an empty commit titled `Verify release X.Y.Z`. This builds,
tests and packages all three platforms, then validates the assembled
artifacts and their checksums with read-only permissions. Release attachment
is skipped; the packages remain available only as workflow artifacts.

Ordinary pushes do not build or publish a release. Do not merge this branch
into master or synchronize production-source changes into this branch.

## Files

- [Workflow](.github/workflows/ci.yml)
- [Release and packaging scripts](.github/scripts/)
- [Regression tests, fixtures and local testing instructions](tests/README.md)
- [Full hardware test matrix](https://github.com/oppernerd/goodboy/blob/master/TESTING.md)
- [Published releases](https://github.com/oppernerd/goodboy/releases)

For a local regression run, use a separate checkout or worktree of the
production source and the CMake hook in `tests/regression.cmake`. See the test
README for the commands. This branch is not itself a buildable emulator tree.
