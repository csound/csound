# DSP benchmarks

## poscil

Build a Release configuration, then request the optional target. It is excluded
from the default build and does not run as a CI test.

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
ninja -C build poscil_benchmark
build/tests/benchmarks/poscil_benchmark 64 64 65536 440 60
```

Arguments are `ksmps`, voice count, table length, base frequency and duration
in seconds. The sample rate is 48 kHz. Each voice runs one `poscil` with k-rate
amplitude and frequency, then mixes its output. Voice frequencies differ by
0.25 Hz. The benchmark uses the actual built library and its sample type.

Only the `csoundPerformKsmps` loop is timed, after a one-second warmup rounded
up to a whole block. Setup, compilation and teardown are excluded. Audio device
and file output are disabled. This measures engine dispatch and mixing as well
as the opcode, rather than an isolated interpolation kernel. `elapsed_seconds`
uses a monotonic clock. Run on an otherwise idle machine and increase duration
if timing noise obscures the difference.

Build the baseline and candidate with identical flags in separate worktrees.
Alternate their runs, repeat each case at least seven times, and compare medians.
Record the compiler, CPU, precision and flags. Useful cases include block sizes
1, 16, 32, 64 and 256, one and many voices, table lengths 1000 and 65536, and
positive and negative frequencies. Large frequencies also exercise multiple
table wraps per sample. Do not use emulated x86 timings to justify an AVX2 path.

## Filters with the JIT

`jit_filters.py` times three filters and a delay line in C against the same code as UDOs,
with and without `--enable-jit`. It first checks that compiled and interpreted output are equal.
It needs a build with `USE_JIT`. Give it several programs to compare builds:

```sh
python3 tests/benchmarks/jit_filters.py build/csound [other/csound] --notes 1 8
```

`jit_inlining.py` does the same for UDOs that spend much of their time in calls to other UDOs,
such as ten one-pole filters in a row. It adds `--enable-jit-udo-inline`, and the same code with the
UDOs written out by hand:

```sh
python3 tests/benchmarks/jit_inlining.py build/csound --notes 1 8
```

Some of its UDOs call opcodes or use arrays. `--only tone combs` times just the pieces with one of
these words in their name.

## Range for-in loops

[`range_loop/`](range_loop/README.md) compares a for-in loop over a literal
range against the equivalent while loop, at init time and at control rate. On
builds that lower `[a ... b]` to `genarray`, the loop allocates and fills an
N-element array; on builds that lower it to a counter, it allocates nothing.
It is a wall-clock microbenchmark, not a pass/fail CI check. Run it with the
built `csound` executable; see the linked README for the workload and method.

## Array slice views

[`sliceview/`](sliceview/README.md) compares windowed access through a shared
`sliceview` against a copying `slicearray`. Each window is processed by the
whole-array `sumarray` opcode, so the benchmark has no per-element Csound loop.
It is a wall-clock microbenchmark, not a pass/fail CI check. Run it with the
built `csound` executable; see the linked README for the workload and method.

## vudb

[`vudb/`](vudb/README.md) compares the built-in `vudb` opcode against the
reference pure Csound chain
`lagud(dbamp(rms(asig) + 1e-12), kup, kdown)`. Both paths use the same input
and must agree within about 1 dB per block; the benchmark fails on checksum
mismatch, and `tests/commandline/test_vudb_equivalence.csd` provides
per-block equivalence coverage. It is a wall-clock microbenchmark, not a
pass/fail CI check. Run it with the built `csound` executable; see the linked
README for the workload and method.


Timing alone does not establish correctness. Run
`test_poscil_block_phase.csd` and `test_poscil_sample_bounds.csd` in the command-line
suite. Compare rendered samples and long runs against the scalar version in
each precision mode before adopting a faster path. In particular, replacing
repeated phase additions with `phase + lane * increment` changes rounding and
can accumulate phase drift. Preserve the guard-point read, negative-frequency
wrapping, non-power-of-two tables and inactive samples at note boundaries.
