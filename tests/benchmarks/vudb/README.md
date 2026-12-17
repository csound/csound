# vudb benchmark

`vudb_bench.csd` compares the built-in `vudb` opcode against the reference
pure Csound implementation:

```csound
kdb = lagud(dbamp(rms(aSig) + 1e-12), kKup, kKdown)
kdb = vudb(aSig, kKup, kKdown)
```

The two paths are expected to agree closely, within about 1 dB per control
block, rather than bit-exactly. The benchmark allows a 1 dB average checksum
difference and exits with a failure if the checksum mismatches. Per-block
equivalence coverage for partial blocks, changing/default lag times, and the
sticky full-RMS fallback is in `tests/commandline/test_vudb_equivalence.csd`.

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
- `ksmps = 64` samples per call
- `iReps = 5` timed loop repetitions per control period
- `iCycles = 12` control periods per run
- best of all `60` timed loops per path

Edit `kN`, `iReps`, and `iCycles` in the CSD to change the workload. Keep
`ksmps = 64` in the orchestra header when comparing per-sample times. If you
change `iCycles` or `ksmps`, update the score event duration to cover the
control periods plus margin: `(iCycles + 1) * ksmps / sr`.

Example output (one run pinned to one core; absolute values vary):

```text
N=500 ksmps=64 reps=5 cycles=12
vudb best=0.000048 s  (96.0 ns/call, 1.50 ns/sample)
pure best=0.000805 s  (1610.0 ns/call, 25.16 ns/sample)
pure/vudb time ratio=16.771  (higher is better for vudb)
vudb checksum=-272557.673
pure checksum=-272557.673
checksums match=1
```

The ratio is `pure time / vudb time`, so a value above 1 means `vudb` is
faster. `vudb` owns the whole chain and uses a fused RMS fast path with a
vectorized block update, while the pure Csound chain calls the general-purpose
`rms`, `dbamp` and `lagud` opcodes separately. At small `ksmps` the fixed
per-call overhead is a larger fraction, so the ratio is lower; at large block
sizes the vectorized RMS loop dominates. Blocks with extreme amplitudes or
tiny weights automatically switch that opcode instance to the full RMS
implementation for numerical stability. The switch is sticky: after an extreme
block, subsequent blocks—including ordinary ones—continue using the full
detector until the instance is reinitialized, so mixed workloads measure a
blend of the fast and full paths and should be interpreted accordingly.

## Method

- `rtclock` measures wall time around each call loop only; setup is excluded.
- Each path is warmed once per control period before timing.
- Both paths accumulate their own checksum in the same order over the same
  audio blocks; the printed `checksums match` line verifies agreement within
  the 1 dB allowance, and a mismatch fails the run with a nonzero exit status.
  The command-line test additionally checks every block against the resolved
  `rms`/`dbamp`/`lagud` chain with a 1 dB tolerance.
- The reported values are the best of all repetition and control-period loops.
- Run on an otherwise idle machine. For A/B comparisons, use identical build
  flags, alternate runs, repeat at least five times, pin to one core, and
  compare medians rather than single runs.

This is a wall-clock microbenchmark, not a pass/fail CI check. Absolute timings
and the ratio vary with compiler, CPU, precision mode, SIMD path, cache state,
and system load. The AVX2 path is used when the compiler target supports AVX2
and double samples are enabled; other targets use a portable scalar fallback.
