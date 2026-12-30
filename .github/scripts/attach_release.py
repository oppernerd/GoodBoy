#!/usr/bin/env python3
"""Verify packages, or attach them to a version tag on an explicit release request."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import time

from select_source import requested_tag, clean_source, git, release_version


def sha256(path):
    with path.open("rb") as file:
        return hashlib.file_digest(file, "sha256").hexdigest()


def verified_files(artifacts, version):
    """Verify both artifact members; return only the three release packages."""
    names = {
        "GoodBoy-windows-x86": f"GoodBoy-{version}-windows-x86.zip",
        "GoodBoy-windows-x64": f"GoodBoy-{version}-windows-x64.zip",
        "GoodBoy-linux-amd64-ubuntu-24.04": f"goodboy_{version}_amd64.deb",
    }
    if {p.name for p in artifacts.iterdir()} != set(names):
        raise ValueError("Missing or unexpected build artifacts")
    result = {}
    for folder, filename in names.items():
        directory = artifacts / folder
        package = directory / filename
        checksum = directory / (filename + ".sha256")
        if not directory.is_dir() or directory.is_symlink():
            raise ValueError(f"{folder}: invalid artifact directory")
        if {p.name for p in directory.iterdir()} != {package.name, checksum.name}:
            raise ValueError(f"{folder}: expected exactly one package and its checksum")
        if not all(p.is_file() and not p.is_symlink() and p.stat().st_size
                   for p in (package, checksum)):
            raise ValueError(f"{folder}: invalid or empty package/checksum")
        digest = sha256(package)
        expected = re.fullmatch(r"([0-9a-fA-F]{64})[ \t]+\*?" + re.escape(filename),
                                checksum.read_text(encoding="ascii").strip())
        if not expected or expected[1].lower() != digest:
            raise ValueError(f"{filename}: SHA-256 verification failed")
        result[package.name] = (package, digest)
        # The checksum is a build-artifact integrity check, not a release
        # asset. GitHub exposes the SHA-256 digest of uploaded packages.
    return result


class GitHub:
    """Use the step's configured GH_TOKEN through the official GitHub CLI."""

    def __init__(self, repo):
        self.repo = repo

    def gh(self, *args, **kwargs):
        return subprocess.check_output(["gh", *args], text=True, **kwargs)

    def authenticated_login(self):
        # A PAT can query /user; a GitHub App installation token cannot.
        # Do not echo response bodies, headers or CLI diagnostics on failure.
        return self.gh("api", "user", "--jq", ".login",
                       stderr=subprocess.DEVNULL).strip()

    def api(self, path, *args):
        return json.loads(self.gh("api", f"repos/{self.repo}/{path}", *args))

    def pages(self, path):
        # --paginate emits successive JSON arrays, including with older
        # gh versions that do not support --slurp.
        raw = self.gh("api", f"repos/{self.repo}/{path}?per_page=100", "--paginate")
        decoder = json.JSONDecoder()
        items = []
        while raw.strip():
            raw = raw.lstrip()
            page, end = decoder.raw_decode(raw)
            if not isinstance(page, list):
                raise ValueError("Unexpected GitHub pagination response")
            items.extend(page)
            raw = raw[end:]
        return items

    def verify_tag(self, tag, commit):
        # Resolve lightweight and annotated tags (including nested tags).
        obj = self.api(f"git/ref/tags/{tag}")["object"]
        for _ in range(10):
            if obj["type"] == "commit":
                if obj["sha"] != commit:
                    raise ValueError(f"{tag} no longer points to the built commit")
                return
            if obj["type"] != "tag":
                break
            obj = self.api(f"git/tags/{obj['sha']}")["object"]
        raise ValueError(f"Unable to resolve {tag} to a commit")

    def find_release(self, tag):
        # The authenticated listing includes drafts; do not mistake an
        # unpublished release for an absent release or overwrite its notes.
        matches = [r for r in self.pages("releases") if r["tag_name"] == tag]
        if len(matches) > 1:
            raise ValueError(f"Multiple releases for {tag}; resolve these manually")
        return matches[0] if matches else None

    def create_draft(self, tag, version):
        self.gh("release", "create", tag, "--repo", self.repo, "--verify-tag",
                "--draft", "--title", f"GoodBoy {version}", "--notes", "")

    def assets(self, release):
        return {a["name"]: a for a in self.pages(f"releases/{release['id']}/assets")}

    def asset_matches(self, tag, asset, expected):
        path, digest = expected
        if asset["state"] != "uploaded" or asset["size"] != path.stat().st_size:
            return False
        if asset.get("digest"):
            return asset["digest"] == "sha256:" + digest
        # Older assets may not expose a server-side digest. Download for
        # comparison rather than trusting a name/size match or replacing it.
        with tempfile.TemporaryDirectory() as directory:
            self.gh("release", "download", tag, "--repo", self.repo,
                    "--pattern", path.name, "--dir", directory)
            return sha256(Path(directory) / path.name) == digest

    def upload(self, tag, paths):
        self.gh("release", "upload", tag, "--repo", self.repo, *map(str, paths))


def wait_for_release(api, tag):
    """Wait for GitHub's authenticated release listing to catch up.

    Creating a draft can succeed before it appears in the list. Only retry
    the read: creating another draft or overwriting assets would be unsafe.
    """
    for delay in (0, 1, 2, 4, 8, 16, 30):
        if delay:
            print(f"Waiting {delay}s for release {tag} to become visible", flush=True)
            time.sleep(delay)
        release = api.find_release(tag)
        if release is not None:
            return release
    return None


def valid_login(login):
    # Print only a bounded GitHub login, never arbitrary API response text.
    return isinstance(login, str) and re.fullmatch(
        r"[A-Za-z0-9][A-Za-z0-9_-]{0,38}(?:\[bot\])?", login) is not None


def diagnose_authentication(api, source):
    """Identify the same token used for the subsequent release operations."""
    if source == "github-actions":
        print("::warning title=Release authentication fallback::"
              "GOODBOY_RELEASE_TOKEN is unavailable; using the built-in "
              "GitHub Actions token (github-actions[bot]).", flush=True)
        # This is the known built-in identity, not a successful /user query.
        return "github-actions[bot]"
    if source != "personal":
        raise ValueError("Missing or invalid release authentication source")
    try:
        login = api.authenticated_login()
    except (OSError, subprocess.CalledProcessError):
        raise ValueError("Could not identify GOODBOY_RELEASE_TOKEN via GitHub's "
                         "authenticated-user API; check the personal token. "
                         "No fallback attempted.") from None
    if not valid_login(login) or login.endswith("[bot]"):
        raise ValueError("GOODBOY_RELEASE_TOKEN did not identify a valid personal "
                         "GitHub account; no fallback attempted.")
    print(f"Release authentication: GOODBOY_RELEASE_TOKEN (GitHub user: {login})",
          flush=True)
    return login


def report_release_author(release, login):
    author = release.get("author")
    author_login = author.get("login") if isinstance(author, dict) else None
    if not valid_login(author_login):
        print("::warning title=Release author::Could not determine release author.",
              flush=True)
        return
    print(f"Release author: {author_login}", flush=True)
    if author_login.lower() != login.lower():
        print("::warning title=Release author differs::The release author differs "
              "from the authenticated identity. Existing releases retain their "
              "author when packages are attached; review the attribution manually.",
              flush=True)


def attach(api, tag, version, commit, files, *, login):
    api.verify_tag(tag, commit)
    release = api.find_release(tag)
    if release is None:
        try:
            api.create_draft(tag, version)
        except subprocess.CalledProcessError:
            # A maintainer can create the release while CI is in flight,
            # or creation may have succeeded despite the request failing.
            # Do not retry the mutating request.
            release = wait_for_release(api, tag)
            if release is None:
                raise
        else:
            release = wait_for_release(api, tag)
            if release is None:
                raise ValueError("Draft release is not yet visible after creation; "
                                 "check the Releases page and re-run only the failed job")
    before = api.assets(release)
    # Preflight all existing assets before uploading any new files.
    missing = []
    for name, expected in files.items():
        if name not in before:
            missing.append(expected[0])
        elif not api.asset_matches(tag, before[name], expected):
            raise ValueError(f"{name} already exists with different contents; "
                             "review it manually (nothing will be overwritten)")
    if missing:
        if release.get("immutable"):
            raise ValueError("Release is immutable; its missing assets cannot be attached")
        api.verify_tag(tag, commit)
        # No --clobber: interrupted uploads can be resumed safely using
        # the same run's artifacts, and existing release assets stay intact.
        api.upload(tag, missing)
    api.verify_tag(tag, commit)
    after = wait_for_release(api, tag)
    if after is None or after["id"] != release["id"]:
        raise ValueError("Release changed during attachment")
    assets = api.assets(after)
    for name, expected in files.items():
        if name not in assets or not api.asset_matches(tag, assets[name], expected):
            raise ValueError(f"{name}: uploaded asset could not be verified")
    print(f"Verified {len(files)} release assets: {after['html_url']}")
    report_release_author(after, login)
    if after["draft"]:
        print("Draft retained for maintainer review and publication.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("artifacts", type=Path)
    parser.add_argument("--source", type=Path, required=True)
    parser.add_argument("--commit", required=True)
    parser.add_argument("--tag", required=True)
    parser.add_argument("--verify-only", action="store_true",
                        help="Check locally downloaded artifacts without accessing GitHub Releases")
    args = parser.parse_args()
    event = json.loads(Path(os.environ["GITHUB_EVENT_PATH"]).read_text(encoding="utf-8"))
    tag = requested_tag(event, os.environ["GITHUB_REF"], os.environ["GITHUB_EVENT_NAME"],
                        verification=args.verify_only)
    if not tag or tag != args.tag:
        raise ValueError("Package operation requires the matching explicit branch-push request")
    version = release_version(tag, args.source / "CMakeLists.txt")
    commit = git(args.source, "rev-parse", "HEAD")
    if commit != args.commit:
        raise ValueError("Release source is not the selected build commit")
    clean_source(args.source, commit)
    files = verified_files(args.artifacts, version)
    if args.verify_only:
        for name, (_, digest) in files.items():
            print(f"{digest}  {name}")
        print(f"Verified {len(files)} build packages for {tag} ({commit}); release untouched.")
        return
    api = GitHub(os.environ["GITHUB_REPOSITORY"])
    login = diagnose_authentication(api, os.environ.get("GOODBOY_RELEASE_AUTH_SOURCE"))
    attach(api, tag, version, commit, files, login=login)


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        print(f"Release attachment failed: {error}", file=sys.stderr)
        sys.exit(1)
