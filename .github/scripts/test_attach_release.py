"""Offline release-job tests: no credentials, network or actual releases."""
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest.mock import Mock

import attach_release as job


class FakeGitHub:
    def __init__(self):
        self.release = None
        self.existing = {}
        self.created = 0
        self.uploaded = []
        self.commit = "commit"
        self.bad_upload = False

    def verify_tag(self, tag, commit):
        if commit != self.commit:
            raise ValueError("tag moved")

    def find_release(self, tag):
        return self.release

    def create_draft(self, tag, version):
        self.created += 1
        self.release = {"id": 7, "draft": True, "body": "",
                        "html_url": f"https://example.invalid/releases/{tag}"}

    def assets(self, release):
        return self.existing.copy()

    def asset_matches(self, tag, asset, expected):
        path, digest = expected
        return asset == digest

    def upload(self, tag, paths):
        for path in paths:
            assert path.name not in self.existing
            self.uploaded.append(path.name)
            self.existing[path.name] = "incorrect" if self.bad_upload else job.sha256(path)


class ReleaseJobTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.artifacts = self.root / "artifacts"
        self.artifacts.mkdir()
        self.filenames = {
            "GoodBoy-windows-x86": "GoodBoy-1.2.0-windows-x86.zip",
            "GoodBoy-windows-x64": "GoodBoy-1.2.0-windows-x64.zip",
            "GoodBoy-linux-amd64-ubuntu-24.04": "goodboy_1.2.0_amd64.deb",
        }
        for directory, name in self.filenames.items():
            dest = self.artifacts / directory
            dest.mkdir()
            package = dest / name
            package.write_bytes(("fixture:" + name).encode())
            (dest / (name + ".sha256")).write_bytes(
                f"{job.sha256(package)}  {name}\r\n".encode())
        self.files = job.verified_files(self.artifacts, "1.2.0")
        self.api = FakeGitHub()

    def attach(self):
        job.attach(self.api, "1.2.0", "1.2.0", "commit", self.files)

    def test_create_draft_and_retry(self):
        self.attach()
        self.assertEqual(self.api.created, 1)
        self.assertTrue(self.api.release["draft"])
        self.assertEqual(set(self.api.uploaded), set(self.files))
        self.api.uploaded.clear()
        self.attach()
        self.assertEqual(self.api.created, 1)
        self.assertEqual(self.api.uploaded, [])

    def test_existing_published_release_retains_notes_and_assets(self):
        self.api.create_draft("1.2.0", "1.2.0")
        self.api.release.update(draft=False, body="Maintainer's release notes")
        self.api.existing["unrelated.txt"] = "untouched"
        first, (_, digest) = next(iter(self.files.items()))
        self.api.existing[first] = digest
        self.attach()
        self.assertEqual(self.api.release["body"], "Maintainer's release notes")
        self.assertFalse(self.api.release["draft"])
        self.assertEqual(self.api.existing["unrelated.txt"], "untouched")
        self.assertEqual(set(self.api.uploaded), set(self.files) - {first})

    def test_conflicting_asset_stops_before_upload(self):
        self.api.create_draft("1.2.0", "1.2.0")
        name = list(self.files)[-1]
        self.api.existing[name] = "different"
        with self.assertRaisesRegex(ValueError, "nothing will be overwritten"):
            self.attach()
        self.assertEqual(self.api.existing, {name: "different"})
        self.assertEqual(self.api.uploaded, [])

    def test_moved_tag(self):
        self.api.commit = "other"
        with self.assertRaisesRegex(ValueError, "tag moved"):
            self.attach()
        self.assertEqual(self.api.created, 0)
        self.assertEqual(self.api.uploaded, [])

    def test_immutable_release(self):
        self.api.create_draft("1.2.0", "1.2.0")
        self.api.release["immutable"] = True
        with self.assertRaisesRegex(ValueError, "immutable"):
            self.attach()
        self.assertEqual(self.api.uploaded, [])

    def test_upload_verification(self):
        self.api.bad_upload = True
        with self.assertRaisesRegex(ValueError, "could not be verified"):
            self.attach()

    def test_artifact_missing(self):
        name = self.filenames["GoodBoy-windows-x64"]
        (self.artifacts / "GoodBoy-windows-x64" / name).unlink()
        with self.assertRaisesRegex(ValueError, "expected exactly"):
            job.verified_files(self.artifacts, "1.2.0")

    def test_checksum_mismatch(self):
        path = self.files[self.filenames["GoodBoy-windows-x64"]][0]
        path.write_bytes(b"bad")
        with self.assertRaisesRegex(ValueError, "SHA-256"):
            job.verified_files(self.artifacts, "1.2.0")

    def test_unexpected_report(self):
        (self.artifacts / "regression-windows-x64").mkdir()
        with self.assertRaisesRegex(ValueError, "unexpected build artifacts"):
            job.verified_files(self.artifacts, "1.2.0")

    def test_version_matching(self):
        cmake = self.root / "CMakeLists.txt"
        cmake.write_text("project(GoodBoy VERSION 1.2.0 LANGUAGES CXX)\n")
        for tag in ("1.2.0", "v1.2.0"):
            self.assertEqual(job.release_version(tag, cmake), "1.2.0")
        for tag in ("v1.1.0", "development", "v1.2.0-rc1"):
            with self.assertRaises(ValueError):
                job.release_version(tag, cmake)

    def test_annotated_tag_and_cli_arguments(self):
        api = job.GitHub("owner/repo")
        api.api = Mock(side_effect=[{"object": {"type": "tag", "sha": "annotation"}},
                                    {"object": {"type": "commit", "sha": "commit"}}])
        api.verify_tag("1.2.0", "commit")
        api.gh = Mock()
        api.create_draft("1.2.0", "1.2.0")
        self.assertIn("--draft", api.gh.call_args.args)
        self.assertIn("--verify-tag", api.gh.call_args.args)
        api.upload("1.2.0", [p for p, _ in self.files.values()])
        self.assertNotIn("--clobber", api.gh.call_args.args)

    def test_paginated_draft_listing(self):
        api = job.GitHub("owner/repo")
        api.gh = Mock(return_value='[{"id": 1, "tag_name": "1.1.0"}]\n'
                                    '[{"id": 2, "tag_name": "1.2.0", "draft": true}]')
        self.assertEqual(api.find_release("1.2.0")["id"], 2)

    def test_asset_digest_matches(self):
        api = job.GitHub("owner/repo")
        path, digest = next(iter(self.files.values()))
        asset = {"state": "uploaded", "size": path.stat().st_size,
                 "digest": "sha256:" + digest}
        self.assertTrue(api.asset_matches("1.2.0", asset, (path, digest)))
        asset["digest"] = "sha256:" + "0" * 64
        self.assertFalse(api.asset_matches("1.2.0", asset, (path, digest)))

    def test_release_creation_race(self):
        create = self.api.create_draft
        def race(*args):
            create(*args)
            raise subprocess.CalledProcessError(1, ["gh", "release", "create"])
        self.api.create_draft = race
        self.attach()
        self.assertEqual(set(self.api.uploaded), set(self.files))


if __name__ == "__main__":
    unittest.main()
