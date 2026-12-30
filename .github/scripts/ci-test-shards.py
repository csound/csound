#!/usr/bin/env python3
"""Split native CI tests and check the results against the planned inventory."""

import argparse
from collections import Counter
from fnmatch import fnmatchcase
import json
import math
import os
from pathlib import Path
import re
from statistics import median
import subprocess
import sys
import xml.etree.ElementTree as ET


SOURCE = Path(__file__).resolve().parents[2]

# Keep native Apple backends and shared tests that exercise the Mac build.
MACOS_CTEST_PREFIXES = (
    "CoreMidi", "CpuMeterTests", "Backends/DctTests", "Backends/FftBackendTests",
    "Thread", "PerfThreads", "ParallelEvent", "Realtime", "Atomic", "ApiMessageQueue",
    "EngineTests", "StartFailureTests", "Plugin", "LongPluginSearchPath",
    "plugin_precision_compatibility", "IOTests", "Diskin2", "Soundin", "Sndfile",
    "PortMidi", "RtAudio", "GlobalEnv", "AlignedAllocation", "CsdCompile",
    "OrcCompile", "RmsTests", "float_conversion_fallback", "numeric_type_compatibility",
)
MACOS_CSDS = {
    "fft_array_test.csd", "rfft_array_test.csd", "test_cross2_fft_state.csd",
    "test_pffft_precision.csd", "test_csound_object_audio.csd", "test_csd_midifileb.csd",
    "test_connect_gain.csd", "test_async_diskin2_crossfade.csd", "test_diskin2_nested_reuse.csd",
    "test_fout_array_state.csd", "test_gen01.csd", "test_sliceview_multithread_realtime.csd",
    "test_schedule.csd", "test_compilestr_at_sign.csd", "test_osc_server.csd",
    "test_ftsave_text_roundtrip.csd",
}


def require_same(actual, expected, label):
    """Raise ValueError for missing or extra entries, including duplicates."""
    missing = Counter(expected) - Counter(actual)
    extra = Counter(actual) - Counter(expected)
    if missing or extra:
        raise ValueError(f"{label}: missing {dict(missing)}, extra {dict(extra)}")


def inventory(build):
    """Return configured CTest cases and CSD names allowed by native skip rules."""
    result = subprocess.run(
        ["ctest", "--test-dir", str(build), "--show-only=json-v1"],
        check=True, capture_output=True, text=True,
    )
    ctest = json.loads(result.stdout)["tests"]
    # Use the harness's discovery and native skip rules, including new tests.
    sys.path.insert(0, str(SOURCE / "tests/commandline"))
    from test_metadata import discover_tests
    csd = [test.filename for test in discover_tests(SOURCE / "tests/commandline")
           if not test.skip]
    return ctest, csd


def assign_groups(groups, weights, shards, suite):
    """Place the longest groups first, with stable ordering for equal costs."""
    ranked = [(sum(weights.get(name, 1) for name in group), sorted(group))
              for group in groups]
    totals = [0] * len(shards)
    for cost, group in sorted(ranked, key=lambda item: (-item[0], item[1])):
        index = min(range(len(shards)), key=totals.__getitem__)
        shards[index][suite].extend(group)
        totals[index] += cost


def macos_smoke(groups, csd, changed):
    """Keep whole fixture groups, plus new and changed native CSD tests."""
    groups = [group for group in groups
              if any(name.startswith(MACOS_CTEST_PREFIXES) for name in group)]
    return groups, [name for name in csd if name in MACOS_CSDS
                    or f"tests/commandline/{name}" in changed]


def require_macos_tests(names, csd):
    """Fail both Mac plans if the build omitted an Apple backend or baseline test."""
    # Backend 2 is vDSP. Linux also runs the other FFT and DCT backends.
    for pattern in ("Backends/DctTests.*/2", "Backends/FftBackendTests.*/2",
                    "CoreMidiInputTests.*", "CoreMidiOutputTests.*",
                    "CoreMidiErrorTests.*", "CpuMeterTests.Mach*"):
        if not any(fnmatchcase(name, pattern) for name in names):
            raise ValueError(f"No macOS tests matching {pattern}")
    missing = MACOS_CSDS.difference(csd)
    if missing:
        raise ValueError(f"Missing native macOS smoke tests: {sorted(missing)}")


def partition(ctest, csd, count, timings=None, macos_changes=None, macos_full=False):
    """Assign every test once, keeping linked CTest fixtures on the same shard."""
    if count < 1:
        raise ValueError("Shard count must be positive")
    names = [test["name"] for test in ctest]
    for suite in (names, csd):
        if len(set(suite)) != len(suite):
            raise ValueError("Duplicate test names")
    # Keep fixture setup, consumers and cleanup on the same runner.
    groups = [{name} for name in names]
    fixtures = {}
    for test in ctest:
        for prop in test.get("properties", []):
            if prop["name"] in ("FIXTURES_SETUP", "FIXTURES_REQUIRED", "FIXTURES_CLEANUP"):
                for fixture in prop["value"]:
                    fixtures.setdefault(fixture, set()).add(test["name"])
    for members in fixtures.values():
        linked = [group for group in groups if group & members]
        groups = [group for group in groups if not group & members]
        groups.append(set().union(*linked))
    plan = {}
    if macos_changes is not None:
        # CTest indices refer to the full build, even for the short Mac run.
        plan["inventory"] = {"ctest": sorted(names), "csd": sorted(csd)}
        groups, csd = macos_smoke(groups, csd, macos_changes)
        names = [name for group in groups for name in group]
    if macos_full or macos_changes is not None:
        require_macos_tests(names, csd)
    shards = [{"ctest": [], "csd": []} for _ in range(count)]
    timings = timings or {}
    assign_groups(groups, timings.get("ctest", {}), shards, "ctest")
    assign_groups(([name] for name in csd), timings.get("csd", {}), shards, "csd")
    for shard in shards:
        if not shard["ctest"] or not shard["csd"]:
            raise ValueError("Each shard must contain both CTest and CSD tests")
    plan.update(ctest=sorted(names), csd=sorted(csd), shards=shards)
    validate_plan(plan)
    return plan


def validate_plan(plan):
    """Require nonempty, unique inventories with exactly one slot per test."""
    if not plan["shards"]:
        raise ValueError("No test shards")
    for suite in ("ctest", "csd"):
        expected = plan[suite]
        if not expected or len(set(expected)) != len(expected):
            raise ValueError(f"Invalid {suite} inventory")
        assigned = [name for shard in plan["shards"] for name in shard[suite]]
        require_same(assigned, expected, f"{suite} assignments")


def write_json(path, value):
    """Write formatted JSON, creating any missing parent directories."""
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(value, indent=2) + "\n")


def load_timings(path):
    """Use valid historical costs and give unmeasured tests the default cost."""
    try:
        data = json.loads(path.read_text())
        if not isinstance(data, dict) or any(
                not isinstance(data.get(suite), dict) for suite in ("ctest", "csd")):
            raise ValueError("expected CTest and CSD cost maps")
    except (OSError, ValueError) as error:
        print(f"Using test counts without timing history: {error}", file=sys.stderr)
        return {}
    return {suite: {name: cost for name, cost in data[suite].items()
                    if type(cost) in (int, float) and 1 <= cost <= sys.maxsize}
            for suite in ("ctest", "csd")}


def make_plan(args):
    """Save test assignments with the build paths and source commit they need."""
    ctest, csd = inventory(args.build)
    timings = load_timings(Path(args.timings)) if args.timings else None
    changed = None
    if args.macos_smoke is not None:
        paths = json.loads(args.macos_smoke.read_text())
        if not isinstance(paths, list) or not all(isinstance(path, str) for path in paths):
            raise ValueError("Expected a JSON array of changed paths")
        changed = set(paths)
    plan = partition(ctest, csd, args.count, timings, changed, args.macos_full)
    print(f"Selected {len(plan['ctest'])}/{len(ctest)} CTest cases and "
          f"{len(plan['csd'])}/{len(csd)} CSD tests.")
    # CTest files and linked libraries can hold absolute build paths. Fail
    # explicitly if another runner uses a different workspace or build path.
    plan["source"] = str(SOURCE)
    plan["build"] = str(args.build.resolve())
    plan["commit"] = subprocess.check_output(
        ["git", "rev-parse", "HEAD"], cwd=SOURCE, text=True).strip()
    write_json(args.plan, plan)


def read_plan(path):
    """Load a JSON plan and reject missing or repeated test assignments."""
    plan = json.loads(path.read_text())
    validate_plan(plan)
    return plan


def run_shard(args):
    """Run one shard, check what ran, and return a nonzero status on failure.

    The restored build must match the plan's paths, commit and test inventory.
    Both suites run even if CTest fails; saved reports support the final audit.
    """
    plan = read_plan(args.plan)
    if not 0 <= args.shard < len(plan["shards"]):
        raise ValueError("Shard index is out of range")
    if plan["source"] != str(SOURCE) or plan["build"] != str(args.build.resolve()):
        raise ValueError("Build and test runners must use the same workspace paths")
    commit = subprocess.check_output(
        ["git", "rev-parse", "HEAD"], cwd=SOURCE, text=True).strip()
    if commit != plan["commit"]:
        raise ValueError("Build and test runners checked out different commits")
    ctest, csd = inventory(args.build)
    expected = plan.get("inventory", plan)
    require_same([test["name"] for test in ctest], expected["ctest"], "CTest inventory")
    require_same(csd, expected["csd"], "CSD inventory")
    selected = plan["shards"][args.shard]
    results = args.results.resolve()
    results.mkdir(parents=True, exist_ok=True)
    # The index-file interface also works with the CTest shipped by Ubuntu.
    # Resolve indices from this runner's inventory, after checking its names.
    indices = {test["name"]: index for index, test in enumerate(ctest, start=1)}
    selection = results / "ctest-indices.txt"
    selection.write_text("0,0,1," + ",".join(
        str(indices[name]) for name in selected["ctest"]) + "\n")
    junit = results / "ctest.xml"
    junit.unlink(missing_ok=True)
    test_status = subprocess.run([
        "ctest", "--test-dir", str(args.build),
        "--tests-information", str(selection), "--no-tests=error",
        "--output-on-failure", "--parallel", str(os.cpu_count() or 1),
        "--output-junit", str(junit),
    ]).returncode
    # Run the existing CSD harness with the same executable, plugin directory,
    # timeout, worker count and expected-output checks as the csdtests target.
    csd_dir = args.build.resolve() / "tests/commandline"
    report = csd_dir / "results.txt"
    report.unlink(missing_ok=True)
    csd_status = subprocess.run([
        sys.executable, str(SOURCE / "tests/commandline/test.py"),
        f"--csound-executable={args.build.resolve() / 'csound'}",
        f"--opcode7dir64={args.build.resolve()}",
        f"--source-dir={SOURCE / 'tests/commandline'}",
        *[f"--test={name}" for name in selected["csd"]],
    ], cwd=csd_dir).returncode
    output = report.read_text() if report.exists() else ""
    (results / "csd-results.txt").write_text(output)
    if args.reject_sanitizers and re.search(
            r"AddressSanitizer|UndefinedBehaviorSanitizer|runtime error:", output):
        csd_status = 1
    actual = {
        "shard": args.shard, "commit": commit,
        "ctest": [test.attrib["name"] for test in ET.parse(junit).iter("testcase")],
        "csd": re.findall(r"^\[(?:pass|FAIL)\] Test \d+: .* \((.+)\)$", output, re.M),
    }
    write_json(results / "executed.json", actual)
    for suite in ("ctest", "csd"):
        require_same(actual[suite], selected[suite], f"Executed {suite} tests")
    return int(bool(test_status or csd_status))


def audit(args):
    """Require all shards to report every planned test once at the same commit."""
    plan = read_plan(args.plan)
    reports = [json.loads(path.read_text())
               for path in args.results.rglob("executed.json")]
    require_same([report["shard"] for report in reports],
                 range(len(plan["shards"])), "Completed shards")
    for report in reports:
        if report["commit"] != plan["commit"]:
            raise ValueError("Test report is from another commit")
        for suite in ("ctest", "csd"):
            require_same(report[suite], plan["shards"][report["shard"]][suite],
                         f"Shard {report['shard']} {suite}")
    for suite in ("ctest", "csd"):
        require_same([name for report in reports for name in report[suite]],
                     plan[suite], f"Complete {suite} suite")
    print("Every planned test ran on exactly one shard.")


def record_timings(args):
    """Measure cost relative to the median test on each runner and in each suite."""
    weights = {"ctest": {}, "csd": {}}
    reports = sorted(args.results.rglob("executed.json"))
    if not reports:
        raise ValueError("No test timing reports")
    for report in reports:
        ctest = {
            case.attrib["name"]: float(case.attrib["time"])
            for case in ET.parse(report.with_name("ctest.xml")).iter("testcase")
            if case.find("skipped") is None
        }
        csd = {
            name: float(seconds)
            for name, seconds in re.findall(
                r"^Test \d+: .* \((.+)\)\nReturn Code: [^\n]*\nExecution Time: ([\d.]+)s",
                report.with_name("csd-results.txt").read_text(), re.M)
        }
        for suite, elapsed in (("ctest", ctest), ("csd", csd)):
            durations = {name: value for name, value in elapsed.items()
                         if math.isfinite(value) and value > 0}
            if not durations:
                raise ValueError(f"No {suite} durations in {report.parent}")
            typical = median(durations.values())
            # A slow runner should not make even its short tests look expensive.
            weights[suite].update({name: round(value / typical, 2)
                                   for name, value in durations.items() if value > typical})
    write_json(args.output, weights)


def main():
    """Dispatch plan, run or audit commands and report errors with a failing exit."""
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    plan = commands.add_parser("plan")
    plan.add_argument("--build", required=True, type=Path)
    plan.add_argument("--plan", required=True, type=Path)
    plan.add_argument("--count", type=int, default=4)
    plan.add_argument("--timings", help="JSON file of relative test costs")
    macos = plan.add_mutually_exclusive_group()
    macos.add_argument("--macos-smoke", type=Path, metavar="CHANGED_FILES",
                       help="Add native CSDs from this JSON array of changed paths to the Mac subset")
    macos.add_argument("--macos-full", action="store_true",
                       help="Require Apple backends and run the complete Mac suite")
    plan.set_defaults(function=make_plan)
    run = commands.add_parser("run")
    run.add_argument("--build", required=True, type=Path)
    run.add_argument("--plan", required=True, type=Path)
    run.add_argument("--shard", required=True, type=int)
    run.add_argument("--results", required=True, type=Path)
    run.add_argument("--reject-sanitizers", action="store_true")
    run.set_defaults(function=run_shard)
    check = commands.add_parser("audit")
    check.add_argument("--plan", required=True, type=Path)
    check.add_argument("--results", required=True, type=Path)
    check.set_defaults(function=audit)
    timings = commands.add_parser("timings")
    timings.add_argument("--results", required=True, type=Path)
    timings.add_argument("--output", required=True, type=Path)
    timings.set_defaults(function=record_timings)
    args = parser.parse_args()
    try:
        return args.function(args) or 0
    except (ValueError, OSError, subprocess.CalledProcessError, ET.ParseError) as error:
        print(error, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
