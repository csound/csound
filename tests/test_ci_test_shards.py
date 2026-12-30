"""Check that CI cannot lose tests while dividing them between runners."""

import copy
import importlib.util
import json
from pathlib import Path
import tempfile
from types import SimpleNamespace
import unittest


SCRIPT = Path(__file__).resolve().parents[1] / ".github/scripts/ci-test-shards.py"
SPEC = importlib.util.spec_from_file_location("ci_test_shards", SCRIPT)
shards = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(shards)


class ShardCoverageTests(unittest.TestCase):
    """Keep test grouping and result audits from accepting lost or extra tests."""

    def setUp(self):
        """Use uneven suite sizes to exercise remainder assignment across shards."""
        self.ctest = [{"name": f"unit-{index}"} for index in range(17)]
        self.csd = [SimpleNamespace(filename=f"test-{index}.csd") for index in range(19)]
        self.plan = shards.partition(self.ctest, self.csd, 4)
        self.plan["commit"] = "same-commit"

    def test_partition_covers_each_test_once(self):
        """Assign each test once and keep independent group sizes within one."""
        for suite in ("ctest", "csd"):
            self.assertCountEqual(
                self.plan[suite],
                [name for group in self.plan["shards"] for name in group[suite]],
            )
            sizes = [len(group[suite]) for group in self.plan["shards"]]
            self.assertLessEqual(max(sizes) - min(sizes), 1)

    def test_order_does_not_change_groups(self):
        """Reversing discovery order must leave all assignments unchanged."""
        self.assertEqual(
            shards.partition(self.ctest, self.csd, 4),
            shards.partition(list(reversed(self.ctest)), list(reversed(self.csd)), 4),
        )

    def test_historical_costs_spread_long_tests_between_shards(self):
        """Spread long tests across runners even when their names sort together."""
        costs = {
            "ctest": {f"unit-{index}": 20 for index in range(4)},
            "csd": {f"test-{index}.csd": 20 for index in range(4)},
        }
        plan = shards.partition(self.ctest, self.csd, 4, costs)
        for suite, names in costs.items():
            totals = []
            for group in plan["shards"]:
                self.assertEqual(len(names.keys() & set(group[suite])), 1)
                totals.append(sum(names.get(name, 1) for name in group[suite]))
            self.assertLessEqual(max(totals) - min(totals), 1)
        self.assertEqual(plan, shards.partition(
            list(reversed(self.ctest)), list(reversed(self.csd)), 4, costs))

    def test_transitive_fixtures_stay_together(self):
        """Keep setup, consumers and cleanup together across linked fixtures."""
        self.ctest[0]["properties"] = [{"name": "FIXTURES_SETUP", "value": ["a"]}]
        self.ctest[1]["properties"] = [
            {"name": "FIXTURES_REQUIRED", "value": ["a"]},
            {"name": "FIXTURES_SETUP", "value": ["b"]},
        ]
        self.ctest[2]["properties"] = [{"name": "FIXTURES_REQUIRED", "value": ["b"]}]
        self.ctest[3]["properties"] = [{"name": "FIXTURES_CLEANUP", "value": ["a"]}]
        plan = shards.partition(self.ctest, self.csd, 4,
                                {"ctest": {"unit-0": 20, "unit-1": 15}})
        group = next(group for group in plan["shards"] if "unit-0" in group["ctest"])
        self.assertTrue({"unit-0", "unit-1", "unit-2", "unit-3"} <= set(group["ctest"]))

    def test_empty_group_or_duplicate_name_is_rejected(self):
        """Reject too many shards and ambiguous duplicate test names."""
        for ctest, count in [(self.ctest, 20), (self.ctest + self.ctest[:1], 4)]:
            with self.subTest(count=count), self.assertRaises(ValueError):
                shards.partition(ctest, self.csd, count)

    def test_missing_or_repeated_assignment_is_rejected(self):
        """Catch a lost or repeated test before a saved plan reaches a runner."""
        for suite in ("ctest", "csd"):
            for change in ("missing", "repeated"):
                plan = copy.deepcopy(self.plan)
                if change == "missing":
                    plan["shards"][0][suite].pop()
                else:
                    plan["shards"][0][suite].append(plan["shards"][1][suite][0])
                with self.subTest(suite=suite, change=change), self.assertRaises(ValueError):
                    shards.validate_plan(plan)

    def reports(self):
        """Return independent copies of valid reports that tests can alter."""
        return [dict(shard=index, commit=self.plan["commit"], **copy.deepcopy(group))
                for index, group in enumerate(self.plan["shards"])]

    def audit(self, reports):
        """Audit temporary files laid out like downloaded CI result artifacts."""
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            plan_path = root / "plan.json"
            plan_path.write_text(json.dumps(self.plan))
            for index, report in enumerate(reports):
                shards.write_json(root / str(index) / "executed.json", report)
            shards.audit(SimpleNamespace(plan=plan_path, results=root))

    def test_complete_execution_passes(self):
        """Accept a complete set of reports that match the saved plan."""
        self.audit(self.reports())

    def test_skipped_group_is_rejected(self):
        """Require a report from every planned shard."""
        with self.assertRaisesRegex(ValueError, "Completed shards"):
            self.audit(self.reports()[1:])

    def test_duplicate_group_is_rejected(self):
        """Reject two reports claiming to cover the same shard."""
        reports = self.reports()
        with self.assertRaisesRegex(ValueError, "Completed shards"):
            self.audit(reports + reports[:1])

    def test_wrong_commit_is_rejected(self):
        """Reject stale results even when their test names match the plan."""
        reports = self.reports()
        reports[0]["commit"] = "another-commit"
        with self.assertRaisesRegex(ValueError, "another commit"):
            self.audit(reports)

    def test_missing_extra_and_wrong_group_results_are_rejected(self):
        """Match each suite to its shard, including swapped or unplanned tests."""
        for suite in ("ctest", "csd"):
            for change in ("missing", "extra", "wrong-group"):
                reports = self.reports()
                if change == "missing":
                    reports[0][suite].pop()
                elif change == "extra":
                    reports[0][suite].append("unplanned-test")
                else:
                    reports[0][suite][0], reports[1][suite][0] = (
                        reports[1][suite][0], reports[0][suite][0])
                with self.subTest(suite=suite, change=change), self.assertRaises(ValueError):
                    self.audit(reports)


class MacOSSmokeTests(unittest.TestCase):
    def setUp(self):
        self.label = {"name": "LABELS", "value": ["other", "macos-smoke"]}
        self.ctest = [{"name": "PluginTests.Unmarked"}]
        self.ctest += [{"name": name, "properties": [self.label]} for name in (
            "NewSuite.Renamed", "Backends/DctTests.RoundTrip/2",
            "Backends/FftBackendTests.Scale/2", "CpuMeterTests.MachCounters",
            "CoreMidiErrorTests.Client", "CoreMidiOutputTests.Send", "CoreMidiInputTests.Map",
        )]
        self.csd = [
            SimpleNamespace(filename="moved/renamed.csd", macos_smoke=True),
            SimpleNamespace(filename="arrays/new.csd", macos_smoke=False),
            SimpleNamespace(filename="untouched.csd", macos_smoke=False),
        ]

    def test_selected_tests_keep_fixtures_and_full_inventory(self):
        self.ctest += [
            {"name": "setup", "properties": [{"name": "FIXTURES_SETUP", "value": ["plugin"]}]},
            {"name": "NewSuite.Load",
             "properties": [{"name": "FIXTURES_REQUIRED", "value": ["plugin"]}, self.label]},
        ]
        changed = {"tests/commandline/arrays/new.csd", "tests/commandline/moved/renamed.csd",
                   "tests/commandline/skipped.csd", "examples/untouched.csd"}
        plan = shards.partition(self.ctest, self.csd, 1, macos_changes=changed)
        self.assertCountEqual(plan["inventory"]["ctest"], [t["name"] for t in self.ctest])
        self.assertCountEqual(plan["inventory"]["csd"], [t.filename for t in self.csd])
        self.assertCountEqual(plan["shards"][0]["ctest"], [t["name"] for t in self.ctest[1:]])
        self.assertCountEqual(plan["shards"][0]["csd"], ["moved/renamed.csd", "arrays/new.csd"])

    def test_no_changes_still_selects_smoke_suite(self):
        plan = shards.partition(self.ctest, self.csd, 1, macos_changes=set())
        self.assertEqual(plan["csd"], ["moved/renamed.csd"])
        self.assertIn("NewSuite.Renamed", plan["ctest"])
        self.assertNotIn("PluginTests.Unmarked", plan["ctest"])
        full = shards.partition(self.ctest, self.csd, 1, macos_full=True)
        self.assertCountEqual(full["csd"], [t.filename for t in self.csd])
        self.assertCountEqual(full["ctest"], [t["name"] for t in self.ctest])

    def test_missing_apple_backend_or_csd_is_an_error(self):
        for mode in ({"macos_changes": set()}, {"macos_full": True}):
            with self.subTest(mode=mode):
                for test in self.ctest[2:]:
                    with self.subTest(test=test["name"]), self.assertRaisesRegex(ValueError, "No macOS"):
                        shards.partition([t for t in self.ctest if t != test], self.csd, 1, **mode)
                with self.assertRaisesRegex(ValueError, "No native CSDs"):
                    shards.partition(self.ctest, self.csd[1:], 1, **mode)
                unmarked = self.ctest[:-1] + [{"name": self.ctest[-1]["name"]}]
                with self.assertRaisesRegex(ValueError, "CoreMidiInputTests"):
                    shards.partition(unmarked, self.csd, 1, **mode)


class TimingTests(unittest.TestCase):
    def test_invalid_cost_entries_leave_other_costs_usable(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "timings.json"
            shards.write_json(path, {"ctest": {"long": 2.5, "bad": "20",
                                               "infinite": float("inf")},
                                     "csd": {"zero": 0, "boolean": True}})
            self.assertEqual(shards.load_timings(path), {"ctest": {"long": 2.5}, "csd": {}})

    def test_timing_costs_account_for_runner_speed(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            for index, scale in enumerate((1, 4)):
                report = root / str(index)
                report.mkdir()
                (report / "executed.json").write_text("{}")
                xml = []
                csd = []
                for name, cost in (("short", 1), ("typical", 2), ("long", 10)):
                    xml.append(f'<testcase name="{name}-{index}" time="{cost * scale}"/>')
                    csd.append(f'Test 1: {name} ({name}-{index}.csd)\nReturn Code: 0\n'
                               f'Execution Time: {cost * scale:.2f}s\n')
                (report / "ctest.xml").write_text("<testsuite>" + "".join(xml) + "</testsuite>")
                (report / "csd-results.txt").write_text("".join(csd))
            output = root / "timings.json"
            shards.record_timings(SimpleNamespace(results=root, output=output))
            self.assertEqual(shards.load_timings(output), {
                "ctest": {"long-0": 5, "long-1": 5},
                "csd": {"long-0.csd": 5, "long-1.csd": 5},
            })


if __name__ == "__main__":
    unittest.main()
