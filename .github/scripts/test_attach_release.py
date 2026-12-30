"""Offline release-job tests: no credentials, network or actual releases."""
from contextlib import redirect_stdout
from io import StringIO
import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest.mock import Mock, patch

import attach_release as job
from select_source import BRANCH_REF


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
                        "author": {"login": "maintainer"},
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
        job.attach(self.api, "1.2.0", "1.2.0", "commit", self.files,
                   login="maintainer")

    def call_main(self, subject, *, verify_only=False, tag="1.2.0", commit="commit",
                  auth_source=None):
        source = self.root / "source"
        source.mkdir(exist_ok=True)
        (source / "CMakeLists.txt").write_text("project(GoodBoy VERSION 1.2.0 LANGUAGES CXX)\n")
        event = self.root / "event.json"
        event.write_text(json.dumps({"ref": BRANCH_REF, "deleted": False,
                                     "head_commit": {"message": subject}}))
        argv = ["attach_release.py", str(self.artifacts), "--source", str(source),
                "--commit", commit, "--tag", tag]
        if verify_only:
            argv.append("--verify-only")
        env = {"GITHUB_EVENT_PATH": str(event), "GITHUB_REF": BRANCH_REF,
               "GITHUB_EVENT_NAME": "push", "GITHUB_REPOSITORY": "owner/repo"}
        if auth_source is not None:
            env["GOODBOY_RELEASE_AUTH_SOURCE"] = auth_source
        with patch.dict(os.environ, env, clear=True), patch("sys.argv", argv), \
                patch.object(job, "git", return_value="commit"), \
                patch.object(job, "clean_source"):
            job.main()

    def test_verify_only_validates_without_creating_api_client(self):
        with patch.object(job, "GitHub") as github, patch.object(job, "attach") as attach, \
                patch.object(job, "diagnose_authentication") as diagnose:
            self.call_main("Verify release 1.2.0", verify_only=True, auth_source="personal")
            github.assert_not_called()
            attach.assert_not_called()
            diagnose.assert_not_called()

    def test_verify_only_rejects_corrupted_artifact_without_api(self):
        next(iter(self.files.values()))[0].write_bytes(b"corrupted")
        with patch.object(job, "GitHub") as github, patch.object(job, "attach") as attach:
            with self.assertRaisesRegex(ValueError, "SHA-256"):
                self.call_main("Verify release 1.2.0", verify_only=True)
            github.assert_not_called()
            attach.assert_not_called()

    def test_verify_request_cannot_publish_even_without_verify_flag(self):
        with patch.object(job, "GitHub") as github, patch.object(job, "attach") as attach:
            with self.assertRaisesRegex(ValueError, "matching explicit"):
                self.call_main("Verify release 1.2.0")
            github.assert_not_called()
            attach.assert_not_called()

    def test_verify_only_requires_a_matching_verify_request(self):
        with patch.object(job, "GitHub") as github, patch.object(job, "attach") as attach:
            for subject, tag in (("Release 1.2.0", "1.2.0"),
                                 ("Fix CI", "1.2.0"),
                                 ("Verify release 1.2.0", "1.3.0")):
                with self.assertRaisesRegex(ValueError, "matching explicit"):
                    self.call_main(subject, verify_only=True, tag=tag)
            github.assert_not_called()
            attach.assert_not_called()

    def test_verify_only_rejects_wrong_build_commit(self):
        with patch.object(job, "GitHub") as github, patch.object(job, "attach") as attach:
            with self.assertRaisesRegex(ValueError, "not the selected build commit"):
                self.call_main("Verify release 1.2.0", verify_only=True, commit="other")
            github.assert_not_called()
            attach.assert_not_called()

    def test_release_request_still_calls_attachment(self):
        with patch.object(job, "GitHub") as github, patch.object(job, "attach") as attach:
            github.return_value.authenticated_login.return_value = "maintainer"
            self.call_main("Release 1.2.0", auth_source="personal")
            github.assert_called_once_with("owner/repo")
            attach.assert_called_once_with(github.return_value, "1.2.0", "1.2.0",
                                           "commit", self.files, login="maintainer")

    def test_release_request_with_bot_fallback(self):
        output = StringIO()
        with patch.object(job, "GitHub") as github, patch.object(job, "attach") as attach, \
                redirect_stdout(output):
            self.call_main("Release 1.2.0", auth_source="github-actions")
            github.return_value.authenticated_login.assert_not_called()
            attach.assert_called_once_with(github.return_value, "1.2.0", "1.2.0",
                                           "commit", self.files, login="github-actions[bot]")
        self.assertIn("::warning title=Release authentication fallback::", output.getvalue())
        self.assertIn("github-actions[bot]", output.getvalue())

    def test_invalid_personal_token_stops_before_attachment(self):
        private = "SYNTHETIC_PRIVATE_RESPONSE"
        error = subprocess.CalledProcessError(1, ["gh", "api", "user"],
                                              output=private, stderr=private)
        output = StringIO()
        with patch.object(job, "GitHub") as github, patch.object(job, "attach") as attach, \
                redirect_stdout(output):
            github.return_value.authenticated_login.side_effect = error
            with self.assertRaisesRegex(ValueError, "No fallback attempted") as raised:
                self.call_main("Release 1.2.0", auth_source="personal")
            attach.assert_not_called()
        self.assertNotIn(private, str(raised.exception))
        self.assertNotIn(private, output.getvalue())

    def test_missing_auth_selector_stops_before_attachment(self):
        with patch.object(job, "GitHub") as github, patch.object(job, "attach") as attach:
            with self.assertRaisesRegex(ValueError, "invalid release authentication source"):
                self.call_main("Release 1.2.0")
            github.return_value.authenticated_login.assert_not_called()
            attach.assert_not_called()

    def test_existing_bot_draft_reports_author_without_changing_it(self):
        self.api.create_draft("1.2.0", "1.2.0")
        self.api.release["author"] = {"login": "github-actions[bot]"}
        output = StringIO()
        with redirect_stdout(output):
            self.attach()
        self.assertEqual(self.api.created, 1)
        self.assertEqual(self.api.release["author"]["login"], "github-actions[bot]")
        self.assertEqual(set(self.api.uploaded), set(self.files))
        self.assertIn("Release author: github-actions[bot]", output.getvalue())
        self.assertIn("::warning title=Release author differs::", output.getvalue())

    def test_new_personal_draft_reports_matching_author(self):
        output = StringIO()
        with redirect_stdout(output):
            self.attach()
        self.assertIn("Release author: maintainer", output.getvalue())
        self.assertNotIn("::warning", output.getvalue())

    def test_login_diagnostic_uses_same_cli_token_without_logging_it(self):
        api = job.GitHub("owner/repo")
        secret = "ghp_" + "x" * 36
        output = StringIO()
        with patch.dict(os.environ, {"GH_TOKEN": secret}), \
                patch.object(subprocess, "check_output", return_value="oppernerd\n") as cli, \
                redirect_stdout(output):
            self.assertEqual(job.diagnose_authentication(api, "personal"), "oppernerd")
            cli.assert_called_once_with(["gh", "api", "user", "--jq", ".login"],
                                        text=True, stderr=subprocess.DEVNULL)
        self.assertIn("GitHub user: oppernerd", output.getvalue())
        self.assertNotIn(secret, output.getvalue())

    def test_unexpected_identity_response_is_not_logged(self):
        api = Mock()
        for login in ("", "github-actions[bot]", "ghp_" + "x" * 36,
                      "user\n::warning::unexpected", "invalid account"):
            with self.subTest(login=login), redirect_stdout(StringIO()) as output:
                api.authenticated_login.return_value = login
                with self.assertRaisesRegex(ValueError, "valid personal GitHub account"):
                    job.diagnose_authentication(api, "personal")
                self.assertEqual(output.getvalue(), "")

    def test_release_author_is_case_insensitive_and_sanitized(self):
        with redirect_stdout(StringIO()) as output:
            job.report_release_author({"author": {"login": "Maintainer"}}, "maintainer")
            job.report_release_author({"author": {"login": "bad\nresponse"}}, "maintainer")
            job.report_release_author({"author": None}, "maintainer")
        self.assertIn("Release author: Maintainer", output.getvalue())
        self.assertNotIn("Release author differs", output.getvalue())
        self.assertNotIn("bad\nresponse", output.getvalue())
        self.assertEqual(output.getvalue().count("Could not determine release author"), 2)

    def test_create_draft_and_retry(self):
        self.attach()
        self.assertEqual(self.api.created, 1)
        self.assertTrue(self.api.release["draft"])
        self.assertEqual(set(self.api.uploaded), set(self.files))
        self.api.uploaded.clear()
        self.attach()
        self.assertEqual(self.api.created, 1)
        self.assertEqual(self.api.uploaded, [])

    def test_draft_creation_delayed_listing(self):
        # The real release request created a draft, but the next few
        # authenticated list calls did not see it. No extra create or
        # package upload may occur until the draft is visible.
        lookup = self.api.find_release
        hidden = 3

        def delayed(tag):
            nonlocal hidden
            if self.api.release is not None and hidden:
                hidden -= 1
                return None
            return lookup(tag)

        self.api.find_release = delayed
        with patch.object(job.time, "sleep") as sleep:
            self.attach()
        self.assertEqual(self.api.created, 1)
        self.assertEqual(sleep.call_count, 3)
        self.assertEqual(set(self.api.uploaded), set(self.files))

    def test_draft_never_visible_stops_after_bounded_wait(self):
        self.api.find_release = Mock(return_value=None)
        with patch.object(job.time, "sleep") as sleep:
            with self.assertRaisesRegex(ValueError, "re-run only the failed job"):
                self.attach()
        self.assertEqual(self.api.created, 1)
        self.assertEqual(self.api.uploaded, [])
        self.assertEqual([call.args[0] for call in sleep.call_args_list],
                         [1, 2, 4, 8, 16, 30])

    def test_eventually_visible_creation_race(self):
        create = self.api.create_draft
        lookup = self.api.find_release
        hidden = 2

        def race(*args):
            create(*args)
            raise subprocess.CalledProcessError(1, ["gh", "release", "create"])

        def delayed(tag):
            nonlocal hidden
            if self.api.release is not None and hidden:
                hidden -= 1
                return None
            return lookup(tag)

        self.api.create_draft = race
        self.api.find_release = delayed
        with patch.object(job.time, "sleep") as sleep:
            self.attach()
        self.assertEqual(self.api.created, 1)
        self.assertEqual(sleep.call_count, 2)
        self.assertEqual(set(self.api.uploaded), set(self.files))

    def test_wait_for_final_release_listing(self):
        lookup = self.api.find_release
        hidden = 1

        def delayed(tag):
            nonlocal hidden
            if self.api.uploaded and hidden:
                hidden -= 1
                return None
            return lookup(tag)

        self.api.find_release = delayed
        with patch.object(job.time, "sleep") as sleep:
            self.attach()
        sleep.assert_called_once_with(1)
        self.assertEqual(self.api.created, 1)
        self.assertEqual(set(self.api.uploaded), set(self.files))

    def test_only_packages_are_published(self):
        # Checksums are mandatory for integrity verification, but remain
        # inside the workflow artifacts rather than cluttering the release.
        self.assertEqual(set(self.files), set(self.filenames.values()))
        self.attach()
        self.assertEqual(set(self.api.uploaded), set(self.filenames.values()))
        self.assertEqual(len(self.api.uploaded), 3)
        self.assertFalse(any(name.endswith(".sha256") for name in self.api.uploaded))

    def test_old_checksum_assets_are_not_modified(self):
        self.api.create_draft("1.2.0", "1.2.0")
        name = next(iter(self.files)) + ".sha256"
        self.api.existing[name] = "existing checksum"
        self.attach()
        self.assertEqual(self.api.existing[name], "existing checksum")
        self.assertEqual(set(self.api.uploaded), set(self.filenames.values()))

    def test_missing_build_checksum_rejected(self):
        directory, filename = next(iter(self.filenames.items()))
        (self.artifacts / directory / (filename + ".sha256")).unlink()
        with self.assertRaisesRegex(ValueError, "expected exactly"):
            job.verified_files(self.artifacts, "1.2.0")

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
