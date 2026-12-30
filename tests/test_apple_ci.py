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
            ([".github/README.md", "Top/README.rst"], ("skip", False, False)),
            (["tests/commandline/helper.py", "tests/main.c"], ("smoke", False, False)),
            (["TopLevel/main.c", "platform/ioscross/build.sh"], ("smoke", False, False)),
            (["tests/new_package_test.py"], ("smoke", True, False)),
            (["Top/new_module.c"], ("smoke", True, False)),
            (["tests/c/fixtures/subdir/new_plugin.c"], ("smoke", True, False)),
            (["languages/python/new_binding.py"], ("smoke", True, False)),
            (["installer/macosx/scripts/new_script.sh"], ("smoke", True, False)),
            (["platform/ios/build.sh"], ("smoke", False, True)),
            (["platform/ios/build.sh", "platform/osx/dependencies.env"], ("smoke", True, True)),
            (["CMakeLists.txt"], ("smoke", True, True)),
            (["cmake/modules/new_module.cmake"], ("smoke", True, True)),
            (["include/csound.h"], ("smoke", True, True)),
            (["InOut/new_driver.c"], ("smoke", True, True)),
            ([".github/actions/new_action/action.yml"], ("smoke", True, True)),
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
        for label in ("release", "Release", "apple-packages"):
            event = {"pull_request": {"labels": [{"name": label}]}}
            self.assertEqual(apple.select("pull_request", event, "merge", False), full)

    @patch("subprocess.check_output")
    def test_direct_push_and_missing_base(self, git):
        git.side_effect = ["base", b"Top/main.c\0", "parent", subprocess.CalledProcessError(1, "git")]
        self.assertEqual(apple.select("push", {"before": "base"}, "head", False),
                         ("smoke", True, False, []))
        self.assertEqual(apple.select("push", {"before": "missing"}, "head", False),
                         ("full", True, True, []))

    @patch.dict("os.environ", GITHUB_REPOSITORY="csound/csound")
    @patch("subprocess.check_output")
    def test_only_skip_a_merge_with_the_tested_base_and_tree(self, command):
        # A merge may contain edits beyond the two parents. A run's PR list
        # may be empty after merge, so check the saved result name instead.
        run = {"id": 21, "head_sha": "pr", "pull_requests": []}
        name = "native-results-macos-brew-base-tree"
        for saved, expired, mode in [
            (name, False, "skip"),
            ("native-results-macos-brew-older-tree", False, "smoke"),
            ("native-results-macos-brew-base-unedited", False, "smoke"),
            (name, True, "smoke"),
            (None, False, "smoke"),
        ]:
            with self.subTest(saved=saved, expired=expired):
                command.reset_mock()
                artifacts = [{"name": saved, "expired": expired}] if saved else []
                command.side_effect = [
                    "base pr", "tree\n", json.dumps({"workflow_runs": [run]}),
                    json.dumps({"artifacts": artifacts}), b"platform/ios/build.sh\0"]
                result = apple.select("push", {"before": "base"}, "merge", False)
                self.assertEqual(result, (mode, False, mode == "smoke", []))
                self.assertIn(f"actions/runs/21/artifacts?name={name}",
                              command.call_args_list[3].args[0][-1])

    @patch.dict("os.environ", GITHUB_REPOSITORY="csound/csound")
    @patch("subprocess.check_output")
    def test_success_for_another_pr_head_keeps_checks(self, command):
        runs = {"workflow_runs": [{"id": 21, "head_sha": "other"}]}
        command.side_effect = ["base pr", "tree", json.dumps(runs), b"Top/main.c\0"]
        self.assertEqual(apple.select("push", {"before": "base"}, "merge", False),
                         ("smoke", True, False, []))

    @patch.dict("os.environ", GITHUB_REPOSITORY="csound/csound")
    @patch("subprocess.check_output")
    def test_missing_results_permission_keeps_checks(self, command):
        runs = {"workflow_runs": [{"id": 21, "head_sha": "pr"}]}
        command.side_effect = ["base pr", "tree", json.dumps(runs),
                               subprocess.CalledProcessError(1, "gh"), b"Top/main.c\0"]
        self.assertEqual(apple.select("push", {"before": "base"}, "merge", False),
                         ("smoke", True, False, []))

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
