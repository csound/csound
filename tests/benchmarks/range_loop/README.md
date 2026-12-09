# Range for-in loop benchmark

`range_loop_bench.csd` compares a for-in loop over a literal range with the
equivalent hand-written while loop, at init time and at control rate:

```csound
for i in [0 ... N-1] do ... od

i = 0
while i <= N-1 do ... od
```

Both forms run the same body. On builds that lower `[a ... b]` to `genarray`,
the for-in form allocates and fills an N-element array before iterating, and
reads each value back with `##array_get`. On builds that lower the range to a
counter, the for-in form allocates nothing and uses one `loople`/`loopge`
opcode for increment, comparison and branch, so it is also cheaper than the
while loop's separate compare and jump.

## Run

Build a Release configuration and run the benchmark with the built executable:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
./build/csound -n -d -m0 tests/benchmarks/range_loop/range_loop_bench.csd
```

Do not use `-I` (i-time-only): printf does not emit its output in that mode.

Default workload:

- i-time: `iN = 1,000,000` iterations, best of `5` runs
- k-time: `kN = 100,000` iterations, `5` loops run inside a single control period

Edit `iN`, `kN` and the repetition counts in the CSD to change the workload. A
larger `iN` makes the baseline slower still, because the array it allocates
grows with N (8 MB for N = 1,000,000 in double precision), while the counter
path allocates nothing.

## Example output

Candidate build (counter lowering), one run pinned to one core (expect
run-to-run variation):

```text
i-time N=1000000 reps=5
for   best=0.121321 s  (121.3 ns/iteration)
while best=0.217314 s  (217.3 ns/iteration)
for/while time ratio=0.558  (1.0 means the loop costs nothing extra)
range checksum=2499997500000.0
while checksum=2499997500000.0
checksums match=1
k-time N=100000 reps=5
for   best=0.007398 s  (74.0 ns/iteration)
while best=0.009476 s  (94.8 ns/iteration)
for/while time ratio=0.781  (1.0 means the loop costs nothing extra)
range checksum=24999750000.0
while checksum=24999750000.0
checksums match=1
```

Baseline build (genarray lowering) for the same file, median of seven
alternating runs pinned to one core:

```text
baseline   i-for 141.1 ns   i-while 220.3 ns   k-for 96.0 ns   k-while 139.1 ns
candidate  i-for 113.5 ns   i-while 204.7 ns   k-for 73.4 ns   k-while 141.8 ns
```

The while loop is the control: it is unchanged between the two builds. The
for-in form is about 1.2x faster at init time and 1.3x faster at control rate
for this trivial body; the counter also allocates nothing, so the gain grows
with the size of the range and the work in the body.
The ratio is `for time / while time`, so a value below 1 means the for-in form
is faster than the explicit loop. Each path accumulates its own checksum, and
the benchmark prints both plus a `checksums match=1` line, so the two timings
can be seen to cover the same values. A `match=0` would mean the paths did
different work and the comparison is meaningless.

## Method

- `rtclock` measures wall time around each loop only; setup is excluded.
- The reported values are the best of the repetition count.
- The k-time workload repeats its loops inside one control period so the
  measurement is not dominated by note and control-cycle overhead.
- Absolute times and the ratio vary with host, cache state, and system load.
- Each loop accumulates into its own checksum, printed at the end, so the body
  cannot be optimized away and the two paths are compared against each other.

For A/B comparisons, build the baseline and candidate with identical flags in
separate worktrees, alternate their runs, repeat each at least five times, and
compare medians. Pin each run to one core (for example `taskset -c 3`) to keep
scheduler migrations from dominating the difference. Record the compiler, CPU,
precision and flags.
