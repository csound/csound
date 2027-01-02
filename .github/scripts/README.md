# CI build reuse and test groups

`setup-build` sets a CPU-based build limit. Unix jobs use Ninja. Windows jobs
build one MSBuild project at a time and let `/MP` use the runner's CPUs to
compile that project's source files. This keeps the combined compiler worker
count within the CPU limit. Docker build steps pass the limit and vcpkg cache
path into their containers. The legacy
Emscripten job keeps serial Make builds because its library targets write the
same archive. Its dependency cache remains enabled.

The vcpkg cache stores binary archives, not an installed dependency tree.
vcpkg still checks each package's build inputs before reusing it. Cache keys
include the runner image, architecture, job, vcpkg revision and build files.
Compiler caches also separate matrix variants, and ccache checks source,
headers, compiler contents and flags. Each compiler cache is limited to 256 MB.

`install-apt` shares downloaded packages between jobs with the same package
list, recommendation setting and runner image. APT still refreshes repository
metadata and checks package versions and hashes. It uses the runner's CMake
and Ninja when present. Recommendations stay enabled unless a caller opts out.
Native builds and their test groups use the same package list and cache key.
Downloads use Ubuntu's HTTPS archive on hosted x64 runners, with timeouts and
retries. Save package archives right after installation so later failures do
not discard them.

`fetch-archive` caches the pinned WASI, Wasmtime and ESP32 downloads by SHA-256.
It checks the checksum on every use, including cache hits, before extraction.

The macOS installer uses source revisions from `platform/osx/dependencies.env`.
Its cache key includes the SDK, compiler, build tools, both target architectures
and dependency build scripts. Save these libraries before packaging changes
their install names. Update a revision or build script to refresh that cache.

## Linux test groups

The Ubuntu apt-get and Linux sanitizer jobs each build once and publish a
tar archive, which keeps executable permissions and symlinks. Four test
jobs restore that build at the same path and use the same
source commit. The Ubuntu build and test jobs install the pinned Wasmtime C API
at the same path. The Ubuntu build and the test group that compiles the Wasmtime
fixture also install the pinned WASI SDK.
`ci-test-shards.py` discovers both full suites, keeps CTest fixtures together,
and divides each suite between the runners. It checks each runner's actual
JUnit and CSD results against its assigned tests. The final jobs keep the
original check names and require every group to pass, with no missing or
repeated test results. Existing native skip rules still apply.

Ubuntu assigns longer tests first using historical timings. The final check
saves each test's cost relative to the median for its suite and runner, so a
slow runner does not inflate the cost of every test. New tests use the default
cost. Until a timing cache is available, Ubuntu uses a baseline from the
[first sharded run](https://github.com/csound/csound/actions/runs/46192033763)
and the [rebased run](https://github.com/csound/csound/actions/runs/46232501168).

The Linux matrices and the planner both use four groups. Change both together if the
runner capacity changes. Run `python3 tests/test_ci_test_shards.py` when editing
the planner or result checks.

## Apple jobs

`apple-ci.py` reads the full Git diff on Ubuntu. Docs-only changes skip Macs.
Other PRs and direct pushes use one `macos-15` runner for the Homebrew ASan
build, tests and result audit. A merge can reuse a successful PR run only
when the PR head, base and tested Git tree match. The Mac results artifact
records the base and tree in its name. If it expires, the usual path rules
apply. If Git cannot compare the commits, run all Apple checks.

The short run takes its tests from the build and the CSDs.

- Set the CTest label `macos-smoke` where CMake registers a test. For the
  shared `unittests` executable, `tests/c/test_properties.cmake` labels
  whole suites after GoogleTest discovery. New cases in those suites
  inherit the label. Mac CI sets `CSOUND_VERIFY_MACOS_SMOKE` so discovery
  fails if a suite rule no longer matches. Run
  `ctest --test-dir build -N -L macos-smoke` to list the labeled tests.
- Set `macos_smoke = true` in a CSD's `<CsTest>` block to run it on every
  Mac check. New and changed native CSDs also run on the PR that changes
  them. The usual skip rules apply.

The same job then makes a Release build with `USE_JIT` and runs the JIT
compiler's tests, in both modes. Debug and sanitizer builds take hours for them.
`jit_tests` does this on Linux.

`ci-test-shards.py` keeps linked fixtures together. Both Mac modes check
for CoreMIDI, Mach and vDSP coverage and a nonempty CSD baseline.
To reproduce the short run locally, save the changed paths as a JSON
array in `changes.json` (use `[]` for the baseline). Replace
`--macos-smoke changes.json` with `--macos-full` for the full suite.

```sh
python3 .github/scripts/ci-test-shards.py plan --count 1 --build build \
  --plan build/plan.json --macos-smoke changes.json
python3 .github/scripts/ci-test-shards.py run --build build --shard 0 \
  --plan build/plan.json --results build/ci-results
python3 .github/scripts/ci-test-shards.py audit \
  --plan build/plan.json --results build/ci-results
```

Changes to shared build files, CI, public headers or I/O request both
Apple packages. The directory rules in `apple-ci.py` also cover new and
renamed files in each platform's build, installer and test directories.
The installer and iOS jobs share a queue across non-release runs. Release
packages use a separate queue and `macos-latest`. Ubuntu builds the Android
and Daisy packages.

Use **Run workflow** on `csound_builds` to run the full Mac suite and both
packages for a branch. To opt in on a PR, create the `apple-packages` label
if needed and apply it before the next update. The `release` label also
requests full checks. Each night the workflow checks the default branch
unless a nightly run already passed at that commit.
Only a release-labeled merge to `develop` or `main` can publish artifacts.
Publishing waits for the full Mac suite.

`retry-macos-job.py` retries one job once if GitHub confirms it never got a
Mac, all other jobs passed or skipped, and the commit is still current.
Keep its job names in sync with `csound_builds.yml`.
