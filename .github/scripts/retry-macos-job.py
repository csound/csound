#!/usr/bin/env python3
"""Retry a single missed Mac runner when it can unblock the current build."""

import json
import os
import subprocess
from urllib.parse import quote, urlencode


MAC_JOBS = {"MacOS build (brew)", "MacOS build (installer)", "Csound for iOS"}
RUNNER_ERROR = "not acquired by Runner of type hosted"


def api(path):
    return f"repos/{os.environ['GITHUB_REPOSITORY']}/{path}"


def read(path):
    return json.loads(subprocess.check_output(["gh", "api", api(path)]))


def pages(path):
    return json.loads(subprocess.check_output(["gh", "api", "--paginate", "--slurp", api(path)]))


def unassigned_job(jobs):
    """Retry only if every other job passed or was skipped."""
    blocked = [j for j in jobs if j["conclusion"] not in ("success", "skipped")]
    if len(blocked) != 1:
        return None
    job = blocked[0]
    if (job["name"] not in MAC_JOBS or job["labels"] not in (["macos-15"], ["macos-latest"])
            or job["conclusion"] not in ("cancelled", "abandoned")
            or job["runner_id"] or job["steps"]):
        return None
    check_id = job["check_run_url"].rsplit("/", 1)[-1]
    if not check_id.isdecimal():
        return None
    for annotations in pages(f"check-runs/{check_id}/annotations?per_page=100"):
        if any(a["annotation_level"] == "failure" and RUNNER_ERROR in a["message"]
               for a in annotations):
            return job["id"]
    return None


def current_head(run):
    """Avoid reviving superseded PRs or older builds of the same branch."""
    branch, sha = run["head_branch"], run["head_sha"]
    if run["event"] == "pull_request":
        # GitHub can omit pull_requests for forks. Check the source repo and
        # branch as well as the SHA so an unrelated PR cannot match.
        repo = run["head_repository"]
        if not repo:
            return False
        head = f"{repo['owner']['login']}:{branch}"
        query = urlencode({"state": "open", "head": head, "per_page": 100})
        numbers = {pr["number"] for pr in run["pull_requests"]}
        return any((not numbers or pr["number"] in numbers)
                   and pr["head"]["sha"] == sha and pr["head"]["ref"] == branch
                   and (pr["head"]["repo"] or {}).get("id") == repo["id"]
                   for pulls in pages(f"pulls?{query}") for pr in pulls)
    if run["event"] in ("push", "schedule", "workflow_dispatch"):
        return read(f"branches/{quote(branch, safe='')}")["commit"]["sha"] == sha
    return False


def retry(run_id):
    run_path = f"actions/runs/{run_id}"
    jobs = (job for page in pages(f"{run_path}/attempts/1/jobs?per_page=100")
            for job in page["jobs"])
    job_id = unassigned_job(jobs)
    if not job_id:
        print("No single unassigned Mac job to retry.")
        return

    def first_failure(run):
        return (run["run_attempt"] == 1 and run["status"] == "completed"
                and run["conclusion"] == "failure")

    run = read(run_path)
    if not first_failure(run) or not current_head(run):
        print("The run has changed or no longer targets the current head.")
        return
    try:
        subprocess.run(["gh", "api", "--method", "POST", api(f"actions/jobs/{job_id}/rerun")],
                       check=True)
    except subprocess.CalledProcessError:
        # A manual retry may have started while we checked the branch.
        if first_failure(read(run_path)):
            raise
        print("The workflow attempt has already changed.")
    else:
        print(f"Queued a retry for Mac job {job_id}.")


if __name__ == "__main__":
    retry(int(os.environ["RUN_ID"]))
