#!/usr/bin/env python3
"""Choose Apple jobs from the event and the complete Git diff."""

import json
import os
from pathlib import Path
import subprocess


SHARED = ("cmake/", "include/", "InOut/", ".github/actions/setup-build/")
BUILD_FILES = {"CMakeLists.txt", ".github/workflows/csound_builds.yml",
               ".github/scripts/apple-ci.py"}
INSTALLER_FILES = {
    ".github/scripts/build-macos-deps.sh", "tests/macos_installer_plugin_test.py",
    "tests/upgrade_7_0.py", "tests/c/fixtures/requested_opcode_plugin.c",
    "Top/argdecode.c", "Top/csmodule.c", "languages/python/ctcsound.py",
}


def for_changes(paths):
    """Return test mode, installer and iOS flags for a PR or direct push."""
    if all(p.startswith("docs/") or p.endswith((".md", ".rst")) for p in paths):
        return "skip", False, False
    shared = any(p in BUILD_FILES or p.startswith(SHARED) for p in paths)
    installer = shared or any(
        p in INSTALLER_FILES or p.startswith(("platform/osx/", "installer/macosx/"))
        for p in paths)
    ios = shared or any(p.startswith("platform/ios/") for p in paths)
    return "smoke", installer, ios


def results_name(base, sha):
    """Identify both the diff used to select checks and the code they tested."""
    tree = subprocess.check_output(["git", "rev-parse", sha + "^{tree}"], text=True).strip()
    return f"native-results-macos-brew-{base}-{tree}"


def already_passed(event, sha, results=None):
    """Require the actual PR test results. GitHub can update a run's PR refs."""
    repo = os.environ["GITHUB_REPOSITORY"]
    query = (f"repos/{repo}/actions/workflows/csound_builds.yml/runs"
             f"?event={event}&head_sha={sha}&status=success")
    try:
        runs = json.loads(subprocess.check_output(["gh", "api", query]))["workflow_runs"]
        for run in runs:
            if run["head_sha"] != sha:
                continue
            if results is None:
                return True
            path = f"repos/{repo}/actions/runs/{run['id']}/artifacts?name={results}"
            artifacts = json.loads(subprocess.check_output(["gh", "api", path]))["artifacts"]
            if any(a["name"] == results and not a["expired"] for a in artifacts):
                return True
    except subprocess.CalledProcessError:
        # Keep the checks if the token cannot list runs or artifacts.
        return False
    return False


def select(event, payload, sha, release):
    """Return the checks and the list of changed CSDs for the test planner."""
    full = ("full", True, True, [])
    skip = ("skip", False, False, [])
    if release or event == "workflow_dispatch":
        return full
    if event == "schedule":
        return skip if already_passed("schedule", sha) else full
    if event == "pull_request":
        pr = payload["pull_request"]
        if any(label["name"].lower() in ("release", "apple-packages") for label in pr["labels"]):
            return full
        # The checkout is GitHub's test merge. Compare it with its base.
        base = pr["base"]["sha"]
    else:
        base = payload["before"]
        parents = subprocess.check_output(
            ["git", "show", "-s", "--format=%P", sha], text=True).split()
        if (len(parents) == 2 and parents[0] == base
                and already_passed("pull_request", parents[1], results_name(base, sha))):
            return skip
    try:
        diff = subprocess.check_output(
            ["git", "diff", "--no-renames", "--name-only", "-z", base, sha, "--"])
    except subprocess.CalledProcessError:
        # A force push or a new branch can leave us without the old tree.
        return full
    paths = [os.fsdecode(p) for p in diff.split(b"\0") if p]
    csds = [p for p in paths if p.startswith("tests/commandline/") and p.endswith(".csd")]
    return (*for_changes(paths), csds)


if __name__ == "__main__":
    payload = json.loads(Path(os.environ["GITHUB_EVENT_PATH"]).read_text())
    mode, installer, ios, csds = select(
        os.environ["GITHUB_EVENT_NAME"], payload, os.environ["GITHUB_SHA"],
        os.environ.get("RELEASE") == "true")
    print(f"macOS tests {mode}, installer {installer}, iOS {ios}, changed CSDs {len(csds)}")
    results = "native-results-macos-brew"
    if os.environ["GITHUB_EVENT_NAME"] == "pull_request":
        results = results_name(payload["pull_request"]["base"]["sha"], os.environ["GITHUB_SHA"])
    with open(os.environ["GITHUB_OUTPUT"], "a") as out:
        print(f"results={results}", file=out)
        print(f"tests={mode}", file=out)
        print(f"installer={json.dumps(installer)}", file=out)
        print(f"ios={json.dumps(ios)}", file=out)
        print(f"csds={json.dumps(csds)}", file=out)
