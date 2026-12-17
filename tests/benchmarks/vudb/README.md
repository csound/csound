# vudb benchmark

`vudb_bench.csd` compares the built-in `vudb` opcode against the equivalent
pure Csound implementation:

```csound
kdb = lagud(dbamp(rms(aSig) + 1e-12), kKup, kKdown)
kdb = vudb(aSig, kKup, kKdown)
```

Both paths use the default `ihp=10`, the same input signal, and the same
`kup=0.05`, `kdown=0.5` control values.

## Run

Build a Release configuration and run the benchmark with the built executable:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
./build/csound -n -d -m0 tests/benchmarks/vudb/vudb_bench.csd
```

Do not use `-I` (i-time-only): `printf` does not emit its output in that mode.

Default workload:

- `kN = 500` calls per timed loop
- `ksmps = 1024` samples per call
- `iReps = 5` timed loop repetitions per control period
- `iCycles = 12` control periods per run
- best of all `60` timed loops per path

Edit `kN`, `iReps`, and `iCycles` in the CSD to change the workload. Keep
`ksmps = 1024` in the orchestra header when comparing per-sample times.

Example output (one run pinned to one core; absolute values vary):

```text
N=500 ksmps=1024 reps=5 cycles=12
vudb best=0.000200 s  (400.0 ns/call, 0.39 ns/sample)
pure best=0.013230 s  (26460.0 ns/call, 25.84 ns/sample)
pure/vudb time ratio=66.150  (higher is better for vudb)
vudb checksum=-271073.674
pure checksum=-271073.674
checksums match=1
```

The ratio is `pure time / vudb time`, so a value above 1 means `vudb` is
faster. `vudb` owns the whole chain and uses a fused RMS fast path with a
vectorized block update, while the pure Csound chain calls the general-purpose
`rms`, `dbamp` and `lagud` opcodes separately. At small `ksmps` the fixed
per-call overhead is a larger fraction, so the ratio is lower; at large block
sizes the vectorized RMS loop dominates. Blocks with extreme amplitudes or
weights automatically fall back to the full RMS implementation for numerical
stability, so those blocks measure the same general algorithm as the pure
chain.

## Method

- `rtclock` measures wall time around each call loop only; setup is excluded.
- Each path is warmed once per control period before timing.
- Both paths accumulate their own checksum in the same order over the same
  audio blocks; the printed `checksums match` line verifies that they did the
  same work.
- The reported values are the best of all repetition and control-period loops.
- Run on an otherwise idle machine. For A/B comparisons, use identical build
  flags, alternate runs, repeat at least five times, pin to one core, and
  compare medians rather than single runs.

This is a wall-clock microbenchmark, not a pass/fail CI check. Absolute timings
and the ratio vary with compiler, CPU, precision mode, SIMD path, cache state,
and system load. The AVX2 path is used when the compiler target supports AVX2
and double samples are enabled; other targets use a portable scalar fallback.
