#!/usr/bin/env python3
"""Find macOS test groups that GitHub could not assign to a runner."""

import argparse
import json
import os
import re
import subprocess
import sys


JOB_NAME = re.compile(r"macOS ASan - test shard ([1-4]) of 4\Z")
RUNNER_ERROR = "not acquired by Runner of type hosted"


def select_shards(jobs, annotations_for):
    """Return missing zero-based groups only when every other group passed."""
    # Once the fallback got a runner, its result is the test result. A second
    # retry could replace its artifacts or hide a real test failure.
    for job in jobs:
        if job.get("name") == "macOS ASan - recover unassigned groups":
            if (job.get("runner_id") or 0) != 0 or job.get("steps") or job.get("conclusion") == "success":
                return []

    seen = {}
    for job in jobs:
        match = JOB_NAME.fullmatch(job.get("name", ""))
        if match:
            part = int(match.group(1))
            if part in seen:
                return []
            seen[part] = job
    if set(seen) != {1, 2, 3, 4}:
        return []

    missing = []
    for part in range(1, 5):
        job = seen[part]
        if job.get("conclusion") == "success":
            continue
        if (job.get("conclusion") not in ("cancelled", "abandoned")
                or (job.get("runner_id") or 0) != 0
                or job.get("steps")):
            return []
        check_url = job.get("check_run_url") or ""
        check_id = check_url.rsplit("/", 1)[-1]
        if not check_id.isdecimal():
            return []
        annotations = annotations_for(int(check_id))
        if not any(annotation.get("annotation_level") == "failure"
                   and RUNNER_ERROR in annotation.get("message", "")
                   for annotation in annotations):
            return []
        missing.append(part - 1)
    return missing


def github_annotations(check_id):
    """Read all annotations for one check without trusting job text as code."""
    repo = os.environ["GITHUB_REPOSITORY"]
    if not re.fullmatch(r"[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+", repo):
        raise ValueError("Invalid repository name")
    result = subprocess.run(
        ["gh", "api", "--paginate",
         f"repos/{repo}/check-runs/{check_id}/annotations?per_page=100",
         "--jq", ".[] | @json"],
        check=True, capture_output=True, text=True,
    )
    return [json.loads(line) for line in result.stdout.splitlines() if line]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--job-ids", action="store_true")
    args = parser.parse_args()
    jobs = [json.loads(line) for line in sys.stdin if line.strip()]
    shards = select_shards(jobs, github_annotations)
    if args.job_ids:
        names = {job["name"]: job["id"] for job in jobs if "name" in job and "id" in job}
        shards = [names[f"macOS ASan - test shard {shard + 1} of 4"] for shard in shards]
    print(json.dumps(shards, separators=(",", ":")))


if __name__ == "__main__":
    main()
