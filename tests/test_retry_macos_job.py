"""Check the policy for retrying a job that never got a Mac runner."""

import importlib.util
from pathlib import Path
import subprocess
import unittest
from unittest.mock import patch


SCRIPT = Path(__file__).resolve().parents[1] / ".github/scripts/retry-macos-job.py"
SPEC = importlib.util.spec_from_file_location("retry_macos_job", SCRIPT)
retry = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(retry)


class RetryTests(unittest.TestCase):
    def setUp(self):
        self.job = {
            "id": 101, "name": "MacOS build (brew)", "labels": ["macos-15"],
            "conclusion": "cancelled", "runner_id": 0, "steps": [],
            "check_run_url": "https://api.github.com/repos/csound/csound/check-runs/51",
        }
        self.jobs = [{"conclusion": "skipped"}, self.job, {"conclusion": "success"}]
        self.annotation = {
            "annotation_level": "failure",
            "message": "The job was not acquired by Runner of type hosted even after multiple attempts",
        }
        self.run = {
            "event": "pull_request", "status": "completed", "conclusion": "failure",
            "run_attempt": 1, "head_branch": "fix/a&b", "head_sha": "abc",
            "head_repository": {"id": 1, "owner": {"login": "contributor"}},
            "pull_requests": [],
        }
        self.pr = {
            "number": 7,
            "head": {"repo": {"id": 1}, "ref": "fix/a&b", "sha": "abc"},
        }

    def pages(self, path):
        return {
            "actions/runs/10/attempts/1/jobs?per_page=100": [{"jobs": self.jobs}],
            "check-runs/51/annotations?per_page=100": [[], [self.annotation]],
            "pulls?state=open&head=contributor%3Afix%2Fa%26b&per_page=100": [[self.pr]],
        }[path]

    def attempt(self):
        with patch.object(retry, "pages", self.pages), patch("builtins.print"), \
                patch.object(retry, "read", return_value=self.run), \
                patch.dict("os.environ", GITHUB_REPOSITORY="csound/csound"), \
                patch.object(subprocess, "run") as post:
            retry.retry(10)
        return post

    def test_targets_one_unassigned_job_for_a_current_fork_pr(self):
        for name in retry.MAC_JOBS:
            self.job["name"] = name
            self.attempt().assert_called_once_with(
                ["gh", "api", "--method", "POST", "repos/csound/csound/actions/jobs/101/rerun"],
                check=True)

    def test_requires_an_isolated_runner_failure(self):
        for change in ({"steps": [{"name": "Checkout"}]}, {"runner_id": 123},
                       {"name": "Linux"}, {"labels": ["ubuntu-latest"]},
                       {"check_run_url": "/invalid"}, {"conclusion": "failure"}):
            self.assertIsNone(retry.unassigned_job([dict(self.job, **change)]))
        for other in ({"conclusion": "failure"}, self.job):
            self.assertIsNone(retry.unassigned_job(self.jobs + [other]))

    def test_rejects_an_unrelated_cancellation(self):
        self.annotation["annotation_level"] = "warning"
        self.attempt().assert_not_called()
        self.annotation.update(annotation_level="failure", message="Cancelled by user")
        self.attempt().assert_not_called()

    def test_skips_reruns_and_cancelled_workflows(self):
        self.run.update(run_attempt=2)
        self.attempt().assert_not_called()
        self.run.update(run_attempt=1, conclusion="cancelled")
        self.attempt().assert_not_called()

    def test_skips_closed_or_outdated_prs(self):
        with patch.object(retry, "pages", return_value=[[]]):
            self.assertFalse(retry.current_head(self.run))
        self.run["head_sha"] = "old"
        self.attempt().assert_not_called()
        self.run.update(head_sha="abc", pull_requests=[{"number": 8}])
        self.attempt().assert_not_called()

    def test_checks_branch_tip_for_push_schedule_and_dispatch(self):
        for event in ("push", "schedule", "workflow_dispatch"):
            self.run["event"] = event
            with patch.object(retry, "read", return_value={"commit": {"sha": "abc"}}) as read:
                self.assertTrue(retry.current_head(self.run))
                read.assert_called_once_with("branches/fix%2Fa%26b")
            with patch.object(retry, "read", return_value={"commit": {"sha": "new"}}):
                self.assertFalse(retry.current_head(self.run))


if __name__ == "__main__":
    unittest.main()
