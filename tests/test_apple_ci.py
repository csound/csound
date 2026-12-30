"""Check which changes need a Mac and when a prior run covers a commit."""

import importlib.util
import json
from pathlib import Path
import subprocess
import unittest
from unittest.mock import patch


SCRIPT = Path(__file__).resolve().parents[1] / ".github/scripts/apple-ci.py"
SPEC = importlib.util.spec_from_file_location("apple_ci", SCRIPT)
apple = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(apple)


class AppleChecks(unittest.TestCase):
    def test_paths(self):
        for paths, expected in [
            (["docs/diagrams/array.svg", "README.md"], ("skip", False, False)),
            (["Engine/insert.c", "BUILD.md"], ("smoke", False, False)),
            (["tests/macos_installer_plugin_test.py"], ("smoke", True, False)),
            (["Top/csmodule.c"], ("smoke", True, False)),
            (["platform/ios/build.sh"], ("smoke", False, True)),
            (["platform/ios/build.sh", "platform/osx/dependencies.env"], ("smoke", True, True)),
            (["include/csound.h"], ("smoke", True, True)),
            ([".github/workflows/csound_builds.yml"], ("smoke", True, True)),
        ]:
            with self.subTest(paths=paths):
                self.assertEqual(apple.for_changes(paths), expected)

    @patch("subprocess.check_output")
    def test_pr_includes_changed_csd_and_both_sides_of_renames(self, git):
        git.return_value = b"platform/ios/old.h\0new.h\0tests/commandline/arrays/a b.csd\0"
        event = {"pull_request": {"base": {"sha": "base"}, "labels": []}}
        self.assertEqual(apple.select("pull_request", event, "merge", False),
                         ("smoke", False, True, ["tests/commandline/arrays/a b.csd"]))
        git.assert_called_once_with(["git", "diff", "--no-renames", "--name-only",
                                     "-z", "base", "merge", "--"])

    def test_releases_and_manual_requests_always_get_full_checks(self):
        full = ("full", True, True, [])
        self.assertEqual(apple.select("push", {}, "head", True), full)
        self.assertEqual(apple.select("workflow_dispatch", {}, "head", False), full)
        for label in ("release", "apple-packages"):
            event = {"pull_request": {"labels": [{"name": label}]}}
            self.assertEqual(apple.select("pull_request", event, "merge", False), full)

    @patch("subprocess.check_output")
    def test_direct_push_and_missing_base(self, git):
        git.side_effect = ["base", b"Top/main.c\0", "parent", subprocess.CalledProcessError(1, "git")]
        self.assertEqual(apple.select("push", {"before": "base"}, "head", False),
                         ("smoke", False, False, []))
        self.assertEqual(apple.select("push", {"before": "missing"}, "head", False),
                         ("full", True, True, []))

    @patch.dict("os.environ", GITHUB_REPOSITORY="csound/csound")
    @patch("subprocess.check_output")
    def test_only_skip_a_merge_with_the_tested_parent_pair(self, command):
        for base, expected in [("base", "skip"), ("older", "smoke")]:
            run = {"head_sha": "pr", "pull_requests": [{"base": {"sha": base}}]}
            command.side_effect = ["base pr", json.dumps({"workflow_runs": [run]}), b"Top/main.c\0"]
            self.assertEqual(apple.select("push", {"before": "base"}, "merge", False)[0], expected)

    @patch.dict("os.environ", GITHUB_REPOSITORY="csound/csound")
    @patch("subprocess.check_output")
    def test_nightly_needs_a_prior_success_for_this_commit(self, api):
        api.side_effect = ['{"workflow_runs":[]}', '{"workflow_runs":[{"head_sha":"head"}]}',
                           subprocess.CalledProcessError(1, "gh")]
        for mode in ("full", "skip", "full"):
            self.assertEqual(apple.select("schedule", {}, "head", False)[0], mode)
            self.assertIn("event=schedule&head_sha=head&status=success", api.call_args[0][0][-1])


if __name__ == "__main__":
    unittest.main()
