#!/usr/bin/env python3
"""Resolve a branch-only CI request to one clean master source commit."""
import argparse
import json
import os
from pathlib import Path
import re
import subprocess
import sys

VERSION_TAG = re.compile(r"v?([0-9]+\.[0-9]+\.[0-9]+)")

BRANCH_REF = "refs/heads/release-infrastructure"


def release_version(tag, cmake):
    match = VERSION_TAG.fullmatch(tag)
    if not match:
        raise ValueError(f"{tag!r} is not a version tag")
    version = match[1]
    declared = re.search(r"^project\(GoodBoy VERSION ([0-9]+\.[0-9]+\.[0-9]+)\s",
                         cmake.read_text(encoding="utf-8"), re.MULTILINE)
    if not declared or declared[1] != version:
        raise ValueError(f"Version tag {tag} does not match CMakeLists.txt")
    return version


def requested_tag(event, ref, event_name, *, verification=False):
    if ref != BRANCH_REF or event_name != "push":
        raise ValueError("This workflow only accepts release-infrastructure pushes")
    if event.get("ref") != BRANCH_REF or event.get("deleted"):
        raise ValueError("Not a live release-infrastructure push")
    head = event.get("head_commit")
    if not head or not isinstance(head.get("message"), str):
        raise ValueError("Missing push head commit message")
    # Only the subject of the last commit is a request. Ordinary pushes
    # never create or modify any release, even if a version tag exists.
    subject = head["message"].splitlines()[0] if head["message"] else ""
    prefix = "Verify release " if verification else "Release "
    if not subject.startswith(prefix):
        return ""
    tag = subject.removeprefix(prefix)
    if not VERSION_TAG.fullmatch(tag):
        raise ValueError(f"Request must be exactly '{prefix}X.Y.Z' or '{prefix}vX.Y.Z'")
    return tag


def git(source, *args):
    return subprocess.check_output(["git", "-C", str(source), *args], text=True).strip()


def clean_source(source, commit):
    # Refuse the accidental merged-infrastructure tree, even if it is
    # reachable from master. Keep CI files and fixtures out of source tags.
    paths = git(source, "ls-tree", "-r", "--name-only", commit, "--", ".github", "tests")
    if paths:
        raise ValueError("Source commit contains .github/ or tests/; infrastructure must stay isolated")


def select(source, tag):
    if not VERSION_TAG.fullmatch(tag):
        raise ValueError("A valid explicit release request is required")
    master = git(source, "rev-parse", "HEAD")
    # Full checkout of master has all tags, including annotated tags.
    commit = git(source, "rev-parse", "--verify", f"refs/tags/{tag}^{{commit}}")
    if subprocess.run(["git", "-C", str(source), "merge-base", "--is-ancestor",
                       commit, master], check=False).returncode:
        raise ValueError(f"{tag} does not point to a commit on master")
    if not re.fullmatch(r"[0-9a-f]{40}", commit):
        raise ValueError("Unexpected source commit identity")
    clean_source(source, commit)
    subprocess.run(["git", "-C", str(source), "checkout", "--detach", commit], check=True)
    release_version(tag, source / "CMakeLists.txt")
    return commit


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    args = parser.parse_args()
    event = json.loads(Path(os.environ["GITHUB_EVENT_PATH"]).read_text(encoding="utf-8"))
    ref, event_name = os.environ["GITHUB_REF"], os.environ["GITHUB_EVENT_NAME"]
    tag = requested_tag(event, ref, event_name)
    mode = "release"
    if not tag:
        tag = requested_tag(event, ref, event_name, verification=True)
        mode = "verify"
    if not tag:
        raise ValueError("No explicit release or verification request")
    commit = select(args.source, tag)
    print(f"Source: {commit} ({tag}); mode: {mode}; infrastructure: {os.environ['GITHUB_SHA']}")
    with open(os.environ["GITHUB_OUTPUT"], "a", encoding="utf-8") as output:
        print(f"commit={commit}\ntag={tag}\nmode={mode}", file=output)


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        print(f"Source selection failed: {error}", file=sys.stderr)
        sys.exit(1)
