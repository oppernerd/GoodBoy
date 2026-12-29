"""Branch-only release request and real local Git source selection tests."""
import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest.mock import patch

import select_source as selector


class SourceSelectionTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.source = self.root / "source"
        self.source.mkdir()
        self.git("init", "--initial-branch=master")
        self.git("config", "user.name", "CI fixture")
        self.git("config", "user.email", "ci@example.invalid")
        self.write_version("1.2.0")
        self.git("add", "CMakeLists.txt")
        self.git("commit", "-m", "Bump version")
        self.tagged = self.git("rev-parse", "HEAD")
        self.git("tag", "1.2.0")
        self.git("tag", "-a", "v1.2.0", "-m", "Release 1.2.0")
        self.write_version("1.3.0")
        self.git("commit", "-am", "Continue development")
        self.master = self.git("rev-parse", "HEAD")

    def git(self, *args):
        return subprocess.check_output(["git", "-C", str(self.source), *args],
                                       text=True, stderr=subprocess.PIPE).strip()

    def write_version(self, version):
        (self.source / "CMakeLists.txt").write_text(
            f"project(GoodBoy VERSION {version} LANGUAGES CXX)\n")

    def test_select_tag_not_current_master(self):
        self.assertEqual(selector.select(self.source, "1.2.0"), self.tagged)
        self.assertEqual(self.git("rev-parse", "HEAD"), self.tagged)
        self.assertEqual(self.git("rev-parse", "master"), self.master)
        self.assertEqual(self.git("status", "--porcelain"), "")

    def test_annotated_tag(self):
        self.assertEqual(selector.select(self.source, "v1.2.0"), self.tagged)

    def test_mismatched_version(self):
        self.git("tag", "1.4.0", self.tagged)
        with self.assertRaisesRegex(ValueError, "does not match"):
            selector.select(self.source, "1.4.0")

    def test_missing_tag(self):
        with self.assertRaises(subprocess.CalledProcessError):
            selector.select(self.source, "1.4.0")

    def test_tag_on_infrastructure_branch(self):
        self.git("switch", "-c", "release-infrastructure")
        self.write_version("1.4.0")
        self.git("commit", "-am", "Infrastructure-only revision")
        self.git("tag", "1.4.0")
        self.git("switch", "master")
        with self.assertRaisesRegex(ValueError, "not point to a commit on master"):
            selector.select(self.source, "1.4.0")

    def test_contaminated_master_tag(self):
        (self.source / "tests").mkdir()
        (self.source / "tests" / "fixture").write_text("CI data")
        self.git("add", "tests")
        self.git("commit", "-m", "Accidental merge")
        self.git("tag", "1.3.0")
        with self.assertRaisesRegex(ValueError, "infrastructure must stay isolated"):
            selector.select(self.source, "1.3.0")

    def test_no_request_does_not_select_master(self):
        with self.assertRaisesRegex(ValueError, "explicit release request"):
            selector.select(self.source, "")
        self.assertEqual(self.git("rev-parse", "HEAD"), self.master)

    def check_request_output(self, subject, mode):
        event = self.root / "event.json"
        event.write_text(json.dumps({"ref": selector.BRANCH_REF, "deleted": False,
                                     "head_commit": {"message": subject + "\n\nOptional body"}}))
        output = self.root / "output"
        with patch.dict(os.environ, GITHUB_EVENT_PATH=str(event), GITHUB_OUTPUT=str(output),
                        GITHUB_EVENT_NAME="push", GITHUB_REF=selector.BRANCH_REF,
                        GITHUB_SHA="infrastructure-commit"):
            with patch("sys.argv", ["select_source.py", str(self.source)]):
                selector.main()
        self.assertEqual(output.read_text(), f"commit={self.tagged}\ntag=v1.2.0\nmode={mode}\n")
        self.assertEqual(self.git("rev-parse", "master"), self.master)

    def test_event_and_output_full_path(self):
        self.check_request_output("Release v1.2.0", "release")

    def test_verification_selects_same_tag_in_read_only_mode(self):
        self.check_request_output("Verify release v1.2.0", "verify")


class RequestTests(unittest.TestCase):
    def request(self, text, ref=selector.BRANCH_REF, event_name="push", deleted=False,
                verification=False):
        event = {"ref": ref, "deleted": deleted, "head_commit": {"message": text}}
        return selector.requested_tag(event, ref, event_name, verification=verification)

    def test_release_subjects(self):
        self.assertEqual(self.request("Release 1.2.0"), "1.2.0")
        self.assertEqual(self.request("Release v1.2.0\nMore detail"), "v1.2.0")

    def test_verification_subjects_are_not_release_requests(self):
        for message, tag in (("Verify release 1.2.0", "1.2.0"),
                             ("Verify release v1.2.0\nMore detail", "v1.2.0")):
            self.assertEqual(self.request(message, verification=True), tag)
            self.assertEqual(self.request(message), "")
        self.assertEqual(self.request("Release 1.2.0", verification=True), "")

    def test_ordinary_pushes_do_not_enable_verification(self):
        for message in ("Fix CI", "Update workflow\n\nVerify release 1.2.0",
                        "verification changes", "verify release 1.2.0", ""):
            with self.subTest(message=message):
                self.assertEqual(self.request(message, verification=True), "")

    def test_invalid_verification_requests(self):
        for message in ("Verify release ", "Verify release 1.2.0-rc1",
                        "Verify release 1.2.0 extra", "Verify release refs/tags/1.2.0"):
            with self.assertRaisesRegex(ValueError, "must be exactly"):
                self.request(message, verification=True)

    def test_verification_rejects_non_branch_events(self):
        for ref, event in (("refs/heads/master", "push"),
                           ("refs/tags/1.2.0", "push"),
                           (selector.BRANCH_REF, "workflow_dispatch")):
            with self.assertRaises(ValueError):
                self.request("Verify release 1.2.0", ref, event, verification=True)
        with self.assertRaises(ValueError):
            self.request("Verify release 1.2.0", deleted=True, verification=True)

    def test_ordinary_pushes(self):
        for message in ("Fix CI", "Update workflow\n\nRelease 1.2.0", "Bump version",
                        "release 1.2.0", ""):
            self.assertEqual(self.request(message), "")

    def test_invalid_requests(self):
        for message in ("Release ", "Release 1.2.0-rc1", "Release 1.2.0 extra",
                        "Release refs/tags/1.2.0", "Release １.２.０"):
            with self.assertRaisesRegex(ValueError, "must be exactly"):
                self.request(message)

    def test_non_branch_events(self):
        for ref, event in (("refs/heads/master", "push"),
                           ("refs/tags/1.2.0", "push"),
                           (selector.BRANCH_REF, "workflow_dispatch")):
            with self.assertRaises(ValueError):
                self.request("Release 1.2.0", ref, event)
        with self.assertRaises(ValueError):
            self.request("Release 1.2.0", deleted=True)


if __name__ == "__main__":
    unittest.main()
