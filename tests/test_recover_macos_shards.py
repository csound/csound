"""Check when CI may rerun macOS test groups on one runner."""

import importlib.util
from pathlib import Path
import unittest


SCRIPT = Path(__file__).resolve().parents[1] / ".github/scripts/recover-macos-shards.py"
SPEC = importlib.util.spec_from_file_location("recover_macos_shards", SCRIPT)
recovery = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(recovery)


def job(part, conclusion="success", runner_id=1, steps=None):
    return {
        "id": 100 + part,
        "name": f"macOS ASan - test shard {part} of 4",
        "conclusion": conclusion,
        "runner_id": runner_id,
        "steps": steps,
        "check_run_url": f"https://api.github.com/repos/csound/csound/check-runs/{100 + part}",
    }


class RecoveryTests(unittest.TestCase):
    def setUp(self):
        self.jobs = [job(1, "cancelled", 0), job(2), job(3), job(4, "cancelled", 0)]
        self.annotations = {
            101: [{"annotation_level": "failure", "message":
                   "The job was not acquired by Runner of type hosted even after multiple attempts"}],
            104: [{"annotation_level": "failure", "message":
                   "The job was not acquired by Runner of type hosted even after multiple attempts"}],
        }

    def select(self):
        return recovery.select_shards(self.jobs, lambda check_id: self.annotations.get(check_id, []))

    def test_recovers_only_unassigned_shards(self):
        self.assertEqual(self.select(), [0, 3])

    def test_does_not_hide_a_test_failure(self):
        self.jobs[1]["conclusion"] = "failure"
        self.assertEqual(self.select(), [])

    def test_requires_hosted_runner_annotation(self):
        self.annotations[101] = []
        self.assertEqual(self.select(), [])

    def test_requires_all_four_distinct_jobs(self):
        self.jobs.pop()
        self.assertEqual(self.select(), [])
        self.jobs.append(self.jobs[0].copy())
        self.assertEqual(self.select(), [])

    def test_does_not_retry_a_job_that_started(self):
        self.jobs[0]["runner_id"] = 7
        self.assertEqual(self.select(), [])

    def test_does_not_retry_after_fallback_ran(self):
        self.jobs.append({"name": "macOS ASan - recover unassigned groups",
                          "conclusion": "failure", "runner_id": 9, "steps": []})
        self.assertEqual(self.select(), [])

    def test_allows_retry_if_fallback_never_got_a_runner(self):
        self.jobs.append({"name": "macOS ASan - recover unassigned groups",
                          "conclusion": "cancelled", "runner_id": 0, "steps": None})
        self.assertEqual(self.select(), [0, 3])


if __name__ == "__main__":
    unittest.main()
