# Shared array view benchmark

`sliceview_bench.csd` compares iterating over fixed-size windows of a large
array in two ways:

- `sliceview` — create/update a contiguous shared view of the source array.
- `slicearray` — copy each window into an owned array.

The Csound-level loop visits windows only. Each window is processed by the
whole-array `sumarray` opcode, so there is no per-element Csound loop in either
path.

## Run

Build a Release configuration and run the benchmark with the built executable:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
./build/csound -n -d -m0 tests/benchmarks/sliceview/sliceview_bench.csd
```

Do not use `-I` (i-time-only): `printf` does not emit its output in that mode.
The benchmark does all timed work during initialization and produces no audio.

Default workload:

- `N = 2,048,000` source elements
- `W = 1,024` elements per window
- `2,000` windows
- best of `5` runs

Edit `iN`, `iW`, and `iReps` in the CSD to change the workload. Keep `iN` a
multiple of `iW` so every window has the same length.

Example output:

```text
N=2048000 W=1024 windows=2000 reps=5
sliceview  best=0.001652 s  (0.001 ms/window)
slicearray best=0.017474 s  (0.009 ms/window)
copy/view time ratio=10.577  (higher is better for sliceview)
checksum=20971509760000.0
```

The ratio is `slicearray time / sliceview time`, so a value above 1 means the
shared-view path is faster. Absolute times and the ratio vary with host, cache
state, and system load.

## Method

- `rtclock` measures wall time around each window loop.
- Each path is warmed once before timing.
- The reported values are the best of `iReps` runs.
- Both paths call the same `sumarray` opcode, so the measured difference is the
  cost of copying the window versus updating a view descriptor.
- The copy path writes into a preallocated output array; allocation growth is not
  part of the measurement.

Run on an otherwise idle machine. For A/B comparisons, use the same build flags
and library, alternate the two builds, repeat each case, and compare medians
rather than single runs. Keep generated reports and charts outside the source
tree.

## Limitations

- This is a wall-clock microbenchmark, not a real-time deadline measurement.
- The view path includes view creation/replacement and reference-count handling.
- The view path keeps the source allocation alive through the sidecar; memory
  behavior differs from the copy path.
- `sumarray` is one representative whole-array operation. Substitute
  `maxarray`, `minarray`, or another array-consuming opcode to study a different
  processing cost.

Correctness is covered by the `sliceview` command-line tests in
`tests/commandline/` and by `tests/c/sliceview_test.cpp`. Timing results are not
pass/fail CI checks.
