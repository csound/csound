# JIT compiler for UDOs and instruments

Status: steps 1 to 5 below are implemented, experimental and off by default.
Written 26 December 2026 against `b1896aea6`, and kept up to date with the code since.

Csound turns UDOs and instruments into machine code itself, without LLVM, clang or
any other compiler at run time. It covers any block size, on macOS with arm64, on
Linux and Windows with arm64 or x86-64, and in browsers as WebAssembly. Everything else
keeps running in the interpreter.

Step 1, the spike, asked whether a small in-tree code generator can get most of
the speed of compiled C while matching the interpreter exactly. It can. Step 2
lets a compiled UDO use any opcode, by calling the ones that have no inline
version. Step 3 drops the `setksmps 1` requirement, and accepts any argument types.
Step 4 compiles whole instruments the same way. Step 5 runs a UDO for up to eight
notes at a time, or four on x86-64.
A further option compiles small UDOs into the code that calls them.

## Results

These are from arm64 macOS, except in the sections named for other platforms.

### `setksmps 1`

Apple M3 Pro, the filter described below, ns per voice-sample. Each range is the
fastest to slowest of five runs of four voices.

| `ksmps` | Interpreter | Compiled |
| ---: | ---: | ---: |
| 10 | 37.7 to 38.8 | 5.1 to 5.4 |
| 64 | 36.9 to 40.6 | 5.4 |
| 128 | 35.2 to 36.0 | 5.0 to 5.2 |

At 64 that is about 7 times faster. The same filter in C took 6.1 to 6.2 in an
earlier session. Compiled code can win here because clang turned the clamp into a
conditional select, which every sample waits for, while ours branches and this
test never takes the clamp. Don't expect it to beat clang in general.

UDOs that call opcodes gain less, because the calls themselves still cost the
same. At `ksmps` 64, two sets of five runs:

| UDO body | Interpreter | Compiled | Faster |
| --- | ---: | ---: | ---: |
| Filter with `tanh` instead of the clamp: no calls | 36.5 to 40.0 | 6.1 to 6.3 | 6.0 times |
| That, plus `portk`, a division and a global: 1 call | 50.5 to 50.8 | 14.3 to 15.0 | 3.5 times |
| Two `tone`, `atone`, `dcblock`: 4 calls, nothing else | 21.4 to 22.6 | 10.4 to 10.7 | 2.1 times |

`tanh` itself is a call to the C library, which takes most of the time that is left in
the first one.

The last one gains because the calls skip the interpreter's own work for each
sample, such as copying inputs and outputs.

A bank of eight filters in a `while` loop, with its state in arrays, took 1.6
billion cycles in the interpreter for ten note-seconds at 48 kHz, and 0.2 billion compiled.
That is 8 times faster. It is measured against an interpreter with the fix
for slow array writes, which is not on this branch. Without the fix the
interpreter needs 16.4 billion.

Compiling the filter, which has two of the shapes described below, costs about 17 microseconds.

### Other block sizes

UDOs without `setksmps`, ns per voice-sample. Each range covers five runs of eight UDO
calls in one instrument, alternating between interpreted and compiled, and the last
column compares the medians. Other programs were running, so small differences mean
little.

| UDO body | Style | `ksmps` | Interpreter | Compiled | Faster |
| --- | --- | ---: | ---: | ---: | ---: |
| 10 audio operations | old | 1 | 42.5 to 46.0 | 16.9 to 17.8 | 2.5 times |
| | old | 10 | 6.1 to 11.9 | 4.0 to 5.8 | 1.6 times |
| | old | 64 | 3.2 to 3.7 | 1.6 to 1.8 | 2.2 times |
| | new | 1 | 70.7 to 84.3 | 21.1 to 23.3 | 3.2 times |
| | new | 10 | 7.3 to 7.6 | 3.2 to 3.4 | 2.2 times |
| | new | 64 | 3.4 to 3.5 | 1.2 | 2.9 times |
| 4 audio operations, `tone` and `butterlp` | old | 1 | 29.1 to 30.2 | 23.2 to 24.1 | 1.2 times |
| | old | 10 | 9.6 to 9.9 | 9.3 to 9.7 | 1.0 times |
| | old | 64 | 8.8 to 9.6 | 8.3 to 8.7 | 1.1 times |
| | new | 1 | 47.9 to 52.7 | 28.1 to 30.5 | 1.7 times |
| | new | 10 | 10.7 to 12.0 | 9.4 to 10.4 | 1.2 times |
| | new | 64 | 10.0 to 10.1 | 8.7 to 8.8 | 1.1 times |
| k-rate code and 1 audio operation | old | 1 | 33.6 to 35.0 | 17.0 to 17.5 | 2.0 times |
| | old | 10 | 4.8 to 5.6 | 3.1 to 3.2 | 1.7 times |
| | old | 64 | 1.1 to 1.2 | 0.7 to 0.8 | 1.4 times |
| | new | 1 | 55.8 to 56.8 | 21.4 to 23.1 | 2.4 times |
| | new | 10 | 5.6 to 6.1 | 2.5 to 3.6 | 2.1 times |
| | new | 64 | 0.9 to 1.1 | 0.6 to 0.7 | 1.7 times |

The gain is smaller than with `setksmps 1`, because the interpreter already does a
whole block for each opcode. A UDO that spends its time inside large opcodes
gains almost nothing. At `ksmps` 1, much of what is left is the work around each
UDO call, which these shapes leave alone.

Every UDO with performance code in the command-line test files now compiles: 636
of them, in 339 files. 57 of those get the fast `setksmps 1` loop.

### Whole instruments

Sixteen notes of one instrument, measured the same way. Each includes its
`oscili` and `out`, which are opcode calls.

| Instrument | `ksmps` | Interpreter | Compiled | Faster |
| --- | ---: | ---: | ---: | ---: |
| The filter, with `setksmps 1` | 64 | 40.2 to 41.9 | 9.0 to 10.4 | 4.5 times |
| 10 audio operations | 1 | 46.0 to 47.4 | 17.2 to 18.7 | 2.6 times |
| | 10 | 6.2 to 6.9 | 3.4 to 3.7 | 1.9 times |
| | 64 | 4.0 to 5.1 | 1.7 to 1.9 | 2.3 times |
| k-rate code | 1 | 42.3 to 44.7 | 15.1 to 15.9 | 2.9 times |
| | 10 | 5.4 to 6.0 | 2.7 to 3.0 | 2.1 times |
| | 64 | 1.6 to 1.8 | 1.0 to 1.2 | 1.5 times |
| Two `vco2`, `moogladder` and an envelope | 10 | 85.3 to 88.3 | 82.8 to 88.0 | 1.0 times |
| | 64 | 80.6 to 86.2 | 79.6 to 85.4 | 1.0 times |

The last one shows the limit. A voice built from large opcodes spends its time
inside them, and compiling the instrument around them changes nothing.

Every instrument with performance code in the command-line test files compiles:
3,151 of them. An instrument of 2,000 repeated pairs of lines adds 15 milliseconds
to the start.

### Several notes together

One instrument with an `oscili`, the UDO and `out`, at `ksmps` 64. The figures are ns
per voice-sample for the UDO call alone: the fastest of five runs, less the fastest
without the call. Compiled medians were up to 23% higher.

| Notes | Filter, interpreter | Filter, compiled | Ladder, interpreter | Ladder, compiled |
| ---: | ---: | ---: | ---: | ---: |
| 1 | 36.6 | 5.2 | 80.4 | 15.3 |
| 2 | 37.1 | 3.4 | 80.9 | 8.5 |
| 4 | 36.3 | 2.1 | 83.5 | 4.8 |
| 8 | 36.3 | 1.4 | 82.4 | 2.8 |
| 16 | 36.3 | 1.4 | 80.3 | 3.1 |

The ladder is four one-pole filters with feedback and a clipped, shaped input. With
eight notes the filter is 26 times faster than the interpreter, and the ladder 30
times. Only the UDO gains: the opcodes around it cost what they did before.

### A filter written as a UDO

The low-pass of the `zdf2pole` opcode, rewritten as a UDO with `setksmps 1`. It has a
division for every sample, and its cutoff changes in every block, which takes a
`tan`. The figures are ns per voice-sample for the filter alone, at `ksmps` 64: the
fastest of five runs.

| Version | Notes | Interpreter | Compiled |
| --- | ---: | ---: | ---: |
| The opcode, in C | 1 | 8.2 | 8.9 |
| | 8 | 10.4 | 10.0 |
| UDO, with `tan` outside | 1 | 57.5 | 11.2 |
| | 8 | 56.0 | 2.8 |
| UDO, with `tan` inside | 1 | 82.9 | 12.4 |
| | 8 | 80.7 | 3.4 |

For one note the UDO is up to 1.5 times slower than the opcode. For eight it is about
three times faster, since the opcode can't share its work between notes. All of them give
the same samples.

### Three filters and a delay to run again

[`jit_filters.py`](../tests/benchmarks/jit_filters.py) times four opcodes in C against
the same code as UDOs. The first is the filter above, with `tan` inside. `mvclpf1` is a
Moog ladder, with a cutoff at audio rate. That takes a `log2`, a `floor` and a power of two
for every sample. `biquad` is five multiplications and four additions, with coefficients
that change in every block. `comb` is a delay line with feedback, which the UDOs keep in a
k-rate array of 4,800 values. The UDOs come within 1e-15 of the opcodes. The figures are ns
per voice-sample for that code alone, at `ksmps` 64, on a busy M3 Pro and on the N100
described below.

Each is there twice: with `setksmps 1`, and with a loop such as
`while kn < ksmps do ... aout[kn] = kout ... od`, which computes what only changes
with the block before the loop.

| Machine | Filter | Notes | In C | `setksmps 1`, interpreter | `setksmps 1`, compiled | Loop, interpreter | Loop, compiled |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| M3 Pro | `zdf2pole` | 1 | 9.4 | 82.1 | 9.1 | 70.6 | 9.4 |
| | | 8 | 9.6 | 77.3 | 3.3 | 84.9 | 9.9 |
| | `mvclpf1` | 1 | 16.0 | 190.4 | 21.6 | 223.1 | 25.2 |
| | | 8 | 16.3 | 192.4 | 20.4 | 234.8 | 25.5 |
| | `biquad` | 1 | 1.8 | 47.5 | 3.8 | 68.0 | 4.2 |
| | | 8 | 1.9 | 47.9 | 1.7 | 73.2 | 4.3 |
| | `comb` | 1 | under 1 | 50.6 | 2.3 | 83.7 | 3.3 |
| | | 8 | under 1 | 51.7 | 3.2 | 83.8 | 4.3 |
| N100 | `zdf2pole` | 1 | 15.1 | 92.1 | 11.1 | 78.6 | 14.5 |
| | `mvclpf1` | 1 | 35.3 | 237.1 | 38.4 | 246.3 | 44.3 |
| | `biquad` | 1 | 4.1 | 73.5 | 4.1 | 71.6 | 6.1 |
| | `comb` | 1 | 0.9 | 85.5 | 5.8 | 92.5 | 7.5 |

A loop costs somewhat more, since it counts in floating point and checks the index of every
sample. Notes with a loop also don't run together. While each `ain[kn]` and `aout[kn]` was an
opcode call, one note of the loops on the M3 Pro took 16.2, 34.7 and 6.6.

`mvclpf1` calls `log2` for every sample. C functions still run for one note after the other,
and with 8 notes the code for a sample of one pair is so long that the processor can't start
on the next pair meanwhile. So 2 notes gain more than 8: they take 13.0. While
the power of two was a call to `pow` as well, 8 notes took 33.2 and 2 notes 20.4, and one
note on the N100 50.7.

A filter of four poles gains the most from inline `+=`, since a call also kept its notes
from running together. The figures are for its UDO, whose four state lines are
`ks1 = ks1 + ...` or `ks1 += ...`:

| Machine | Notes | With `=` | With `+=`, as calls | With `+=`, inline |
| --- | ---: | ---: | ---: | ---: |
| M3 Pro | 1 | 13.4 | 21.7 | 12.9 |
| | 8 | 2.6 | 21.6 | 2.6 |
| N100 | 1 | 13.1 | 39.0 | 13.4 |

### arm64 Linux

The machine code is the same as on macOS. These are ns per voice-sample at `ksmps` 64, from
`tests/benchmarks/jit_filters.py`, on one Apple M3 Pro. Linux ran in a Docker container
(Ubuntu 24.04, GCC 13.3).

| UDO with `setksmps 1` | Notes | Interpreter, Linux | Compiled, Linux | Compiled, macOS |
| --- | ---: | ---: | ---: | ---: |
| `zdf2pole` | 1 | 120.7 | 13.2 | 12.4 |
| | 8 | 121.9 | 4.6 | 4.3 |
| `biquad` | 1 | 59.0 | 5.6 | 5.0 |
| | 8 | 59.4 | 2.2 | 1.9 |
| `comb` | 1 | 67.5 | 4.5 | 4.0 |
| | 8 | 67.4 | 4.4 | 4.4 |
| `mvclpf1` | 1 | 295.6 | 30.6 | 29.6 |
| | 8 | 295.2 | 52.0 | 29.6 |

On Linux, running notes of `mvclpf1` together makes each one slower: 37 ns with two notes and
41 with four. It calls `log2` for every sample, for one note after the other. Other arm64
processors have not been measured.

### arm64 Windows

The figures are for one note, in ns per voice-sample at `ksmps` 64, from
`tests/benchmarks/jit_filters.py`, on a machine of GitHub's (`windows-11-arm`, a Cobalt 100)
with Visual Studio 2026. Each range is from two runs, on what may be a shared machine.

| UDO with `setksmps 1` | Interpreter | Compiled |
| --- | ---: | ---: |
| `zdf2pole` | 230 to 258 | 8 |
| `biquad` | 140 to 155 | 4 to 8 |
| `comb` | 132 to 159 | 4 to 6 |
| `mvclpf1` | 527 to 584 | 26 to 29 |

### WebAssembly

In the browser build, the compiler writes WebAssembly, which the browser turns into machine
code. The figures are in ns per voice-sample at `ksmps` 64 for the whole of Csound, on an
Apple M3 Pro. `loop` is the filter as a `while` loop over the samples of an a-rate variable.

| `zdf2pole` | Notes | Interpreter, Chromium | Compiled, Chromium | Interpreter, Node.js | Compiled, Node.js |
| --- | ---: | ---: | ---: | ---: | ---: |
| `setksmps 1` | 1 | 140.6 | 15.6 | 123.2 | 17.0 |
| | 8 | 139.6 | 12.7 | 120.7 | 13.4 |
| `loop` | 1 | 117.2 | 15.6 | 104.8 | 18.4 |
| | 8 | 115.2 | 14.6 | 94.1 | 14.9 |

The Chromium figures are from an AudioWorklet. A worker and the page itself give about the
same. For one note, that is close to what native code costs. Notes don't run together yet, so
eight of them don't get cheaper in the way that they do there.

### x86-64 Linux

An Intel N100 with Ubuntu 24.04 and GCC 13.3, one note, in CPU time. The figures are ns
per voice-sample for the code named, beyond an instrument with only its `oscili`,
`line` and `out`. Each is the fastest of five runs. The last column is the whole
program.

| Code | `ksmps` | Interpreter | Compiled | Faster | Whole program |
| --- | ---: | ---: | ---: | ---: | ---: |
| UDO: the filter | 64 | 52.5 | 5.8 | 9.1 times | 4.5 times |
| UDO: `zdf2pole` low-pass, `tan` inside | 64 | 97.8 | 21.5 | 4.5 times | 3.6 times |
| UDO: `tonek` and `portk` | 64 | 46.0 | 10.9 | 4.2 times | 2.9 times |
| UDO: a delay line in an array | 64 | 113.7 | 8.5 | 13.4 times | 7.5 times |
| Instrument: 24 lines of audio operations | 64 | 27.8 | 6.1 | 4.6 times | 2.6 times |
| Instrument: 40 lines of k-rate code | 16 | 56.6 | 15.8 | 3.6 times | 2.7 times |

Several notes at once are faster still, as shown under "Several notes together on x86-64".

Rounding, `%`, `^` and `taninv2` were opcode calls at first, and became inline code
later. On the same machine, these are the figures for a small UDO with one line that
uses them, `oscili` and `out` included:

| In the UDO | Interpreter | Compiled, opcode calls | Compiled, inline |
| --- | ---: | ---: | ---: |
| None of them | 48.1 | 7.4 | 7.6 |
| `floor` and `frac` | 67.7 | 21.4 | 9.2 |
| `round`, `ceil` and `int` | 75.4 | 21.8 | 9.6 |
| `x % 1` | 80.1 | 44.8 | 36.3 |
| `x ^ 2.5` | 58.0 | 17.5 | 14.1 |
| `x ^ y` | 86.5 | 36.3 | 30.2 |
| `taninv2` | 68.6 | 27.3 | 23.7 |

The last four still call a function of the C library.

### Several notes together on x86-64

An instrument with an `oscili`, the UDO and `out` at `ksmps` 64, in ns per voice-sample for the
UDO alone, compiled. Each is the fastest of five runs. Eight notes run as two groups of
four. The first two UDOs are a state-variable filter and a ladder like those under "Several
notes together", and the others are described under "Three filters and a delay to run again".

| Machine | Notes | State-variable | Ladder | `zdf2pole` | `biquad` | `mvclpf1` | `comb` |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| N100, Linux | 1 | 6.1 | 18.1 | 10.8 | 4.1 | 38.6 | 6.3 |
| | 2 | 4.1 | 13.6 | 7.8 | 3.6 | 42.2 | 6.4 |
| | 4 | 4.0 | 10.0 | 7.7 | 3.8 | 42.3 | 6.3 |
| | 8 | 4.6 | 10.6 | 8.4 | 3.9 | 42.5 | 6.6 |
| i5-1035G1, Windows | 1 | 5.6 | 19.8 | 11.7 | 4.6 | 28.5 | 5.1 |
| | 2 | 3.6 | 12.2 | 6.6 | 3.1 | 28.5 | 4.6 |
| | 4 | 3.6 | 8.1 | 5.6 | 0.5 | 29.5 | 5.1 |
| | 8 | 2.5 | 7.1 | 4.6 | 2.0 | 28.5 | 5.6 |

The figures from Windows are to about 1 ns. `mvclpf1` calls `log2` for every sample, for one
note after the other, and the array in `comb` keeps its notes from running together at all. So
neither gains, and on the N100 `mvclpf1` loses 10%.

### x86-64 Windows

A laptop with an Intel i5-1035G1, Windows 11 and Visual Studio 2022, one note at a `ksmps`
of 64, in the same units. Each is the fastest of two runs interpreted, or four compiled.
Windows counts CPU time in steps of 16 ms, so the interpreter's figures are to about 6 ns and
the compiled ones to about 1.5 ns. UDOs were not compiled into their callers here;
that is measured in the next section.

| UDO with `setksmps 1` | Interpreter | Compiled |
| --- | ---: | ---: |
| `zdf2pole` low-pass, `tan` inside | 228 | 13 |
| `biquad` in orchestra code | 141 | 3 |
| `tonek` and `portk` | 60 | 10 |
| Six variables, three opcode calls | 233 | 20 |
| Six variables, four `sin` | 228 | 13 |

Calls preserve ten of the xmm registers on Windows, so variables could stay in them. That was
tried and wasn't faster: five of six programs took 1 to 4 ns longer, and one took 4 ns less.
The code would have to save all 128 bits of each one that it uses, every time it runs.

### UDOs compiled into their callers

With `--enable-jit-udo-inline`, ns per voice-sample at `ksmps` 64, one note, the best of five
runs. `tests/benchmarks/jit_inlining.py` makes these. The last column is the same code with the
UDOs written out by hand. The machines are an Apple M3 Pro, an Intel
N100 with Linux, and the Windows laptop above.

| On arm64 | Interpreter | Compiled | Inlined | By hand |
| --- | ---: | ---: | ---: | ---: |
| 10 one-pole filters, in a loop over the samples | 221.7 | 172.7 | 7.3 | 6.9 |
| The same, in new-style UDOs | 370.7 | 229.1 | 9.2 | 6.8 |
| 10 one-pole filters, with `setksmps 1` | 213.7 | 176.3 | 7.5 | 7.0 |
| 10 filter sections, in a loop | 517.4 | 192.2 | 18.2 | 17.2 |
| 1 solver, in a loop | 230.9 | 27.0 | 6.7 | 6.9 |
| 10 mixes of audio blocks | 12.0 | 8.7 | 3.4 | 1.9 |
| 10 smoothers that call `portk`, once per block | 4.2 | 4.0 | 2.6 | 2.3 |
| 10 filters that call `tone` | 31.2 | 27.8 | 25.2 | 18.4 |
| 4 comb filters with their delay in an array | 256.5 | 79.7 | 10.5 | 10.5 |
| 4 filters with a loop of their own, next to `tone` | 229.7 | 21.1 | 20.8 | 22.1 |

| On x86-64 Linux | Interpreter | Compiled | Inlined | By hand |
| --- | ---: | ---: | ---: | ---: |
| 10 one-pole filters, in a loop over the samples | 467.1 | 379.6 | 15.9 | 17.1 |
| The same, in new-style UDOs | 557.8 | 436.5 | 16.0 | 16.1 |
| 10 one-pole filters, with `setksmps 1` | 457.2 | 375.4 | 17.4 | 15.8 |
| 10 filter sections, in a loop | 930.0 | 429.4 | 36.5 | 34.9 |
| 1 solver, in a loop | 235.5 | 64.2 | 20.9 | 20.4 |
| 10 mixes of audio blocks | 32.2 | 21.6 | 8.2 | 4.7 |
| 10 smoothers that call `portk`, once per block | 11.4 | 10.5 | 5.5 | 4.2 |
| 10 filters that call `tone` | 46.9 | 37.4 | 29.1 | 23.2 |
| 4 comb filters with their delay in an array | 424.2 | 172.6 | 22.1 | 20.4 |
| 4 filters with a loop of their own, next to `tone` | 262.6 | 26.7 | 25.3 | 35.2 |

| On x86-64 Windows | Interpreter | Compiled | Inlined | By hand |
| --- | ---: | ---: | ---: | ---: |
| 10 one-pole filters, in a loop over the samples | 657 | 387 | 10 | 10 |
| The same, in new-style UDOs | 1,015 | 470 | 14 | 8 |
| 10 one-pole filters, with `setksmps 1` | 584 | 380 | 12 | 8 |
| 10 filter sections, in a loop | 1,701 | 415 | 37 | 35 |
| 1 solver, in a loop | 606 | 69 | 14 | 12 |
| 10 mixes of audio blocks | 26.0 | 15.5 | 5.3 | 4.1 |
| 10 smoothers that call `portk`, once per block | 12.6 | 8.1 | 6.1 | 2.8 |
| 10 filters that call `tone` | 40.7 | 33.8 | 32.6 | 24.0 |
| 4 comb filters with their delay in an array | 669 | 177 | 20 | 18 |
| 4 filters with a loop of their own, next to `tone` | 618.5 | 27.3 | 26.9 | 31.7 |

The figures without decimals are to about 2 ns, because of the clock on Windows, and are the best
of four runs. The others had longer scores.

The four last rows have UDOs that call opcodes, use arrays or loop over single samples. The
filters with a loop of their own stay calls, as explained in "Compiling UDOs into their callers".

These are made to show the cost of calls. Of 18 UDOs from the libsyi library, measured on
arm64, two spend much of their time in calls. An equaliser that makes ten calls for each sample went from 285
compiled to 93 inlined, and a wavefolder from 66 to 36. The others stayed the same.

### Same output

Output is bit-identical to the interpreter in every test, including 2,000 random
UDOs, 800 random instruments and 400 random UDOs played by 2 to 15 notes.
With `--enable-jit-udo-inline`, about 23,000 random programs were compared on arm64, and 2,108
test files with audio gave the same samples. None differed, and 17 vary by themselves.

Rendering the command-line test files with the option off and on also gives the
same samples: 1,322 files with audio, and none that differ. 15 more could not be
compared, because the interpreter's own output varies from run to run, and 5 ran
past the time limit. None of these files has an instrument whose notes can run
together, so step 5 rests on its own tests.

The same comparison on x86-64 Linux gave no differences either: 2,099 files with
audio, 17 whose own output varies, and 8 past the time limit.

On arm64 Linux, 2,560 files were compared with the option off, on, and with UDOs compiled into
their callers. None differed. 619 have audio that isn't silent, 18 vary by themselves, and 7 ran
past the time limit. 384 tests of random programs with new seeds also matched, in builds from both GCC
and Clang.

On arm64 Windows, 2,573 files were compared in the same way, and none differed. 615 have audio
that isn't silent, 19 vary by themselves, and 8 ran past the time limit. The tests of random
programs passed with 96 new seeds each too.

On x86-64 Windows, 2,575 files gave the same samples and exit codes with the option off, on, and
with UDOs compiled into their callers. Of these, 619 have audio that isn't silent.
Another 18 vary by themselves, and 10 ran past the time limit.

In WebAssembly, with Node.js, 2,567 files gave the same samples with the option off, on, and with
UDOs compiled into their callers. 529 have audio that isn't silent. The host had no files for
them and a clock that always starts at the same time. 12 more use `--realtime`, which that build can't run.

## Where this is going

The finished compiler should accept any UDO or instrument, at any `ksmps`,
whatever opcodes it uses. Today's limits are there to keep the first steps
small. They are not requirements of the design.

| Limit today | Intended design |
| --- | --- |
| In a UDO with `setksmps 1`, the fast loop needs scalar arguments and one `xout` | Any arguments |
| `a(k)`, most divisions of audio, and maths functions of audio such as `sin` are opcode calls above a block size of 1 | Compiled |
| Notes only share calls to UDOs with `setksmps 1` that call no opcodes | Larger blocks and more opcodes, if it pays (see "Batching at other block sizes") |
| Notes run one by one with `-j` | Groups for each thread |
| Notes run one by one through code that uses arrays | Together, like the rest |
| UDOs that take arrays or strings stay calls in the code that uses them, with `--enable-jit-udo-inline` | Inlined |
| On x86-64, up to 4 notes run together, two in each register | Four in each, where the processor has AVX2 |
| WebAssembly runs notes one by one, and only in builds without threads | Notes together with SIMD, and code for every thread |
| arm64 macOS, arm64 and x86-64 Linux and Windows, and WebAssembly in browsers | Other platforms through new backends |

The planned order is:

1. **Spike (done):** `setksmps 1`, supported opcodes only.
2. **Mixed code (done):** call any other opcode from compiled code.
3. **Any block size, for all UDOs (done):** group neighbouring a-rate operations into
   shared loops, without changing the order that k-rate code sees. Handle notes
   that start or end inside a block, use SIMD for a-rate loops, and cover the
   by-copy and by-reference call paths.
4. **Whole instruments (done):** hook into the performance loops.
5. **Several voices together with SIMD (done):** the largest gain, and the main
   reason to own the code generator.

Per-sample versions of more opcodes, such as `limit`, tables and oscillators,
are speed improvements that can come in any
order. So can x86-64 on macOS.

Some limits are real. Most of Csound's roughly 1,300 opcode names will probably
never need a per-sample version, because large opcodes spend their time inside
themselves. The debugger needs the interpreter, and so does iOS, where JIT
compilation isn't available to ordinary apps.

## Why start here

With `setksmps 1`, every operator in a UDO is a function call per sample, and
every value goes through memory. This is where the engine costs the most
compared with the work done. It is also the simplest case: k-rate and a-rate
code both run once per sample, so the whole body is one loop.

A small state-variable filter, measured on an Apple M3 Pro with `ksmps=64`:

| Version | ns per voice-sample |
| --- | ---: |
| Interpreter, copy removal on | 46 |
| The same filter in C, `clang -O2 -ffp-contract=off` | 6.9 |

Each is the average of three runs. The interpreter runs varied by about 9%, the C
runs by 2%. The interpreter figure is four voices for 600 seconds, less the time
of the same score with the filter bypassed. C is
6.7 times faster. These were taken before the work started, on a busier machine
than the results above.

## What changes at run time

This section follows the `setksmps 1` filter. "Any block size" below covers the rest.

The filter's body, after overload resolution and copy removal, has 12
performance opcodes:

```text
k.a      kin   <- ain
##mul.kk t1    <- kf, kband
##add.kk klow  <- klow, t1
##sub.kk t2    <- kin, klow
##mul.kk t3    <- kq, kband
##sub.kk khigh <- t2, t3
##mul.kk t4    <- kf, khigh
##add.kk kband <- kband, t4
>.0      t5    <- kband, 4
cngoto   t5, L1
=.k      kband <- 4
L1:
a.k      aout  <- klow
```

Today a block of 64 makes up to 768 calls. The compiled version is one call. It
loads the local variables, runs 64 samples in registers, and stores the
variables back in the same place.

```mermaid
flowchart TD
  subgraph C[When the orchestra compiles]
    A[Resolved opcode chain] --> B{Can this shape be compiled?}
    B -- yes --> D[IR] --> E[Fixed registers] --> F[arm64 code]
  end
  subgraph P[Every block]
    G[useropcd_local_ksmps] --> H{Code available and call eligible?}
    H -- yes --> I[Compiled loop]
    H -- no --> J[Interpreter loop]
    I -- an opcode jumped, failed or stopped the note --> J
    I --> K[Existing tail: zero fill, k-rate outputs]
    J --> K
  end
  B -- no --> J
  F --> I
```

## Any block size

A UDO is compiled into up to three *shapes*. They share one piece of executable
memory.

| Shape | What it runs | Used when |
| --- | --- | --- |
| Sample loop | All of the caller's samples, with its own input and output | `setksmps 1`, scalar arguments |
| One sample | The opcode chain once | The local block is 1, any other case |
| Any block | The opcode chain once | The local block is larger |

The last two replace only the opcode chain. The C functions around it,
`useropcd_local_ksmps`, `useropcd_pass_by_copy` and `useropcd_pass_by_ref`, still
copy inputs and outputs, change sample rates and handle note bounds. That is why
these shapes take any argument types.

**Audio loops.** Neighbouring a-rate operations share one loop, two samples at a
time with NEON, then one more if the block is odd. A k-rate operation can move
ahead of a pending audio loop, unless the loop reads what it writes. Branches,
labels and opcode calls end the loop. A compiler temporary used only inside one
loop is never written to memory.

**Notes that start or end inside a block.** The loops run from the first active
sample to the last. After it, each audio result has its inactive samples set to
zero, if the opcode does that. Globals keep theirs, as in the interpreter.

**Variables the UDO doesn't own.** A by-reference UDO works on its caller's
variables, and the engine points each opcode's arguments there. Compiled code
finds these, plus globals and p-fields, through the argument pointers of an
opcode that uses them. Two names can then mean the same memory. So at init, and
again after an opcode object rebinds its arguments, `jit_bind` checks that

- every pointer is where the code expects it,
- each variable has the same address in all opcodes that use it, and
- no two variables share an address if the code writes either one.

If a check fails, that instance is interpreted.

**What stays an opcode call.** The interpreter's `a(k)` and audio division are
compiled with `-ffast-math`, which can change their arithmetic for larger blocks.
To keep the same bits, compiled code calls those opcodes. Dividing by a constant
power of two is the exception, since multiplying by its reciprocal is exact.
Functions such as `sin` of audio are also opcode calls there. `abs`, `sqrt` and
the rounding opcodes take a few instructions at most, and are compiled.

## Whole instruments

An instrument is a UDO body without a caller, so it uses the same shapes. In the
sample loop shape there is no input or output to handle, only the block's clock
and channels.

`jit_instr_run` is the one entry point. Four loops call it just before their
own loop over the opcodes:

| Loop | Runs |
| --- | --- |
| `kperf_run_instance` | Notes, on one thread |
| `node_perf_instance` | Notes, with `-j` |
| `subinstr` | Subinstruments |
| `perf_instance` | Instances that the `perf` opcode runs |

It returns the opcode that the interpreter should go on after, or none. With
`setksmps 1` it can run all the samples that are left in one go, and tells the
loop how many. `perf_instance` runs them one at a time, because it moves through
the channels in its own way.

Differences from a UDO:

- **Argument pointers never move.** The checks on them run when an instance is
  allocated, not at every init. If one fails, the template's code is dropped.
- **The debugger** has its own loop, which is not touched. `jit_instr_run` also
  does nothing while a debugger is attached.
- **Size.** Instruments can be long, so looking up a variable takes the same time
  however many there are. Past 16,384 values, the instrument is interpreted.

## Several notes together

A recursive filter can't use SIMD on its own, because each sample waits for the last
one. Different notes don't wait for each other. So one vector register holds the
same variable of two notes, and four such pairs run side by side, which also fills
the time the processor would spend waiting.

There is code for 2, 4 and 8 notes. A group of 15 runs as 8, 4, 2 and 1. On x86-64 there
is none for 8, so that is 4, 4, 4, 2 and 1. It has half as many vector registers, and with
8 notes so much went through memory that it was hardly ever faster than two groups of 4. On
arm64, very long UDOs may lack the larger sizes, because of the limit on branches described
under "The compiler". This covers UDOs with a sample loop that calls no opcodes, uses no
globals or p-fields and has no loops of its own.

**Branches become masks.** Two notes in one register can't take different branches.
`jit_ir_mask` turns a branch into a mask of the notes that take it, runs both
sides, and lets each write change only the notes it applies to. If a branch passes
over more than eight operations, the code tests whether any note of the pair needs
them. Running both sides is safe because no compiled operation can fail.

**Notes run in steps.** The UDO call is in the middle of the instrument, so
`jit_voices.c` cuts the instrument at each such call:

```text
before     note 1, note 2, note 3 ...     one after another
the call   all notes at once
after      note 1, note 2, note 3 ...     one after another
```

This changes the order in which opcodes run, so the result must not depend on it:

- Up to the last shared call, opcodes may only touch their own note. They can read
  tables, and globals that the instrument doesn't write.
- After it, each note runs to its end in turn. There, opcodes can also add to the
  output or write globals, such as a reverb send. The output is therefore added up
  in the usual order, and has the same bits.
- A call inside a branch isn't shared, but the instrument can still have others that
  are.
- A UDO whose `xin` or `xout` names a global counts as sharing it. Those two opcodes have no
  perf function, but each call copies their arguments.

If any opcode could do more, such as write a table, use a channel or a shared random
sequence, or stop a note, the notes run one by one as before. The opcodes known to
be safe are a list of names in `jit_voices.c`, checked against the dependency
flags in `interlocks.h`. It holds about 130 common ones. Adding to it is easy, but an
opcode with hidden shared state would change the output without any error.

A plugin or host can add its own version of a listed opcode, such as
`limit.mine`, and that one can do anything. So `jit_create` records the init and
perf functions behind the listed names once Csound has registered its own opcodes
and before anything else can add more. Only those functions count as safe.

**How often it happens.** Rarely yet. We counted 473 pieces that have a UDO or
`ksmps = 1` and play notes on their own, for up to 1.5 seconds of CPU time each.
They come from the manual, soak tests, Cabbage examples and several private
projects, and some are variants of each other. None of them ran any notes
together:

- 78 pieces had notes of one instrument side by side, and in 48 of them that
  instrument calls a UDO.
- The most common obstacle in those instruments is a UDO without `setksmps 1`.
  Next are calls inside branches, and other opcodes that aren't known to be local.
- Only 27 of 3,634 files have a UDO with `setksmps 1` at all.

More opcodes for sample loops wouldn't change this. UDOs that use the caller's
block size would, but the next section shows that they gain little.

**Which notes.** `kperf` takes notes of the same instrument that follow each other in
the active list, up to 64 at once. They need the global `ksmps`, above 1. A note that
starts or ends inside the block runs its own UDO call, and so does one that is left
over. If an opcode fails, its note leaves the group. Each note's UDOs are checked
again for every block, since a UDO can be redefined. That includes whether the new one can
write its inputs, as one that takes them by reference can.

**When it is worth it.** Bringing notes together costs time once a block, and saves some with
each arithmetic operation in each sample. In small blocks, or with a UDO that does little, it
was slower than one note after the other. So a call is only shared if the UDO's arithmetic
operations times `ksmps` are at least 48 on arm64 or 200 on x86-64, and never at a `ksmps` of 1.
This is how much faster 16 notes ran together than one by one, on an M3 Pro and on an N100:

| UDO | Operations | | `ksmps` 2 | 4 | 8 | 16 | 64 |
| --- | ---: | --- | ---: | ---: | ---: | ---: | ---: |
| `ain * 0.5` | 1 | arm64 | 0.92 | 0.96 | 0.98 | 0.98 | 1.00 |
| | | x86-64 | 0.67 | 0.73 | 0.70 | 0.85 | 0.98 |
| State-variable filter | 15 | arm64 | 0.90 | 1.02 | 1.15 | 1.26 | 1.34 |
| | | x86-64 | 0.74 | 1.03 | 0.87 | 1.01 | 1.16 |
| Ladder | 26 | arm64 | 1.11 | 1.25 | 1.50 | 1.64 | 1.75 |
| | | x86-64 | 0.89 | 0.99 | 1.12 | 1.34 | 1.91 |

These are times for the whole instrument, with an `oscili` and `out`. It is only an estimate:
UDOs without feedback gain less than others with as much arithmetic.

### Batching at other block sizes

This is a design, not something we have built. The measurements below argue against
building it next.

**How it would work.** The rules above stay the same: notes run in steps, and only
opcodes known to be local may run before the last shared call. Three things change:

- The UDO is cut at its opcode calls, like the instrument is now. Each stretch
  of compiled code runs for all notes, then each note makes its own opcode call.
- K-rate code puts one note in each lane, with masks for branches. Audio loops
  stay as they are, because they already use SIMD across the samples of one note.
- A UDO with `goto`, a loop of its own, or a call inside a branch runs note by note.
  So does a note that starts or ends inside the block.

**What it could gain.** We sampled 73 pieces with notes side by side, using a
scratch build that includes the engine fixes from csound/csound#3816 and
csound/csound#3817. 22 of them are variants of one piano model, so the table also
gives the mean without those. The last column is the gain if that work cost nothing.

| Work | Mean share of time | Median | Mean without piano | Most it could gain (mean) |
| --- | --- | --- | --- | --- |
| Compiled code | 13.3% | 14.9% | 10.5% | 1.15 times |
| UDO calls and argument copying | 12.3% | 9.1% | 14.0% | 1.14 times |
| Csound's simple recursive filters | 9.2% | 3.3% | 3.6% | 1.10 times |

The real gain for compiled code would be far smaller. In 36 pieces, only about 2% of
the samples inside it landed on arithmetic. The rest were on loads and stores
(43%), and on calls, pointers and checks (55%). Batching adds to the copying,
because values from separate notes have to be gathered into one register.

**Filters gain more, in fewer pieces.** A test program ran the `biquad` loop for
several notes at once, built with the opcode's compiler flags on an M3 Pro:

| Notes | `ksmps = 16` | `ksmps = 64` | `ksmps = 128` |
| --- | --- | --- | --- |
| 2 | 0.6 times | 0.7 times | 0.8 times |
| 4 | 1.0 times | 1.9 times | 2.2 times |
| 8 | 2.0 times | 2.8 times | 4.1 times |

At twice the speed, filters would make the average piece about 1.05 times faster,
and the piece that uses them most about 1.2 times. That assumes every filter call
can be shared, which today's rules don't allow.

The output also differs in the last bits, because `-ffast-math` lets clang order the
sums differently in each version. With `-ffp-contract=off` and no `-ffast-math`, the
two match exactly. So the opcode itself would have to be built that way, which would
change the interpreter's last bits too. See the first open question.

**Better order.**

1. Bring the engine fixes into this branch. On a 40-second piano piece they take
   the compiled version from 44.4 to 20.6 billion cycles, with the same samples.
2. Reduce the cost of a UDO call. Some of it is work repeated in every block that
   could be decided once at init, such as which inputs need a copy.
3. Batch filters, if exact matching can be settled.
4. Batch other block sizes only if a real piece shows the need.

## Hooking into the engine

### The branch goes inside `useropcd_local_ksmps`

The existing function (in `Engine/udo.c`) keeps its setup and its tail. Only
the sample loop between them gets an alternative. This is the sample loop shape:

```c
do {
  if (jit != NULL) {
    status = run_jit_loop(csound, p, jit, &ofs, g_ksmps, &error);
    if (status == JIT_DONE) break;
    jit = NULL;                /* the interpreter finishes this block */
    opstart = /* the opcode to go on from */;
    goto run_chain;
  }
  /* today's loop, which has the run_chain label in it */
} while (...);
```

For the other shapes, `run_jit_cycle` runs just before the interpreter's own
loop over the opcodes, in all three functions. It returns the opcode the
interpreter should go on from, or none if the chain is done.

We must not put a new function in `h.perf`. `udo_callee` recognises UDO calls by
comparing `h.perf` with the known functions, and uses that to advance clocks for
skipped cycles. A new pointer there would be silently missed.

Keeping the setup and tail also settles sample accuracy here. At a local block of 1,
the outer loop already handles note starts and ends through its bounds, and the
tail clears the inactive samples. Compiled code only sees a start and an end.

### Compile from the template, not from a running note

The input is the `INSTRTXT` opcode list with its resolved `OENTRY` pointers.
Local variables are at `lclbas + memBlockIndex`, which is the same for every
instance, and `INSDS` stores `lclbas`. So one piece of code serves all
instances, and it can exist before the first note.

### Ownership

Code belongs to one template, because variable offsets differ between
definitions. `COMPILED_INSTR` points to it, the private part of a template that
follows its `INSTRTXT` (`jit_of`). So no struct in `csoundCore.h` changes, and the
fields of `CSOUND` stay where plugins expect them. Each instance points to its own
template, so a note that is still playing an old definition keeps its old code after
a live recompile. `free_instr_template` frees a template's code with it, and a list
of all code covers a reset. `UOPCODE` holds the code chosen for that call.

### Which opcodes perform

Whether a UDO call has a performance pass is decided by the UDO's body, and a
later compile can define that anew. The merge then changes the entries that
instruments compiled earlier still use, and their new notes link other opcodes than
the code was made for. Notes that play keep those they have linked.

So a `JIT_TEMPLATE` lists which opcodes of its template it performs. When an
instance has linked its chain, `jit_link` compares the two, and the instance only
gets the code if they match (`jit_of_instance`). Otherwise the interpreter runs the
note, until its instrument is compiled again. The same goes for a UDO's instances,
and so for what can be inlined or shared between notes.

### Which thread compiles

Code needs the final variable offsets and the connected arguments. In the first
compile, `jit_compile` follows `instr_prep`. When code is added to a running
engine, an asynchronous compile leaves the merge to the performing thread, so as
much as possible is done before it:

- `prepare_code` runs at the end of `prepare_templates`, on the thread that
  compiles. It puts the arguments in place for the moment, with what the merge
  will most likely make of those that need the live engine. Then
  `jit_compile_ahead` makes the code, with the memory for it, and notes the facts
  it was made from: what each opcode's entry and definition say. Whether a UDO
  performs comes from the compile's own `UDO_RATES`, as its entry only changes in
  the merge.
- `adopt_code` runs in the merge, after `finish_templates`. If the arguments are
  what was expected and the facts are the same, `jit_adopt` publishes the code.
  Otherwise another compile has changed something, and it compiles the template
  again there.
- `jit_plan` runs in the merge. Inlining UDOs and sharing calls between notes
  depend on the code of other templates, which the merge can change.

Code that is not merged is in a
list, which the end of the engine frees. With `--verbose=0x200` it all happens in
the merge, as the messages and the counts belong to the live engine.

For 16 filter UDOs and 16 instruments on an Apple silicon Mac, the first block
after an asynchronous compile spends about 0.35 ms in the merge, and 0.6 ms with
`--enable-jit-udo-inline`. It is about 0.1 ms without the JIT. When the merge still
made all the code, it took 1.05 ms, and 1.2 to 1.35 ms with inlining.

## What compiles

These become inline code. Match on the `perf` function pointer, as
`copy_perf_pair` does, not on opcode names.

| Group | Functions |
| --- | --- |
| Arithmetic | `addkk`, `subkk`, `mulkk`, and the `ak`, `ka`, `aa` forms |
| Division | `divkk`, and `divak`, `divka`, `divaa` for one sample at a time |
| `+=`, `-=`, `*=`, `/=` | `addin`, `addinak`, `addina` and the like, except for shared variables, and `/=` of audio by a number |
| `abs`, `sqrt` | `abs1`, `sqrt1`, `absa`, `sqrta` |
| Rounding | `floor`, `ceil`, `round`, `int` and `frac`, for control and audio signals |
| Functions | `sin`, `cos`, `tan`, `sininv`, `cosinv`, `taninv`, `sinh`, `cosh`, `tanh`, `exp`, `log`, `log2` and `log10`, for control signals or one sample at a time |
| Functions of two numbers | `%`, `taninv2`, and `^` or `pow` without a third argument, in the same cases |
| Assignment | `assign`, `minit`, `laassign`, `gaassign` with one value |
| Rate conversion | `downsamp`, `upsamp`, `interp` |
| Arrays | `array_get` and `array_set` with one or two indexes, for control, init and audio arrays, and `tablength`, which is `lenarray` |
| Comparison | `gt`, `ge`, `lt`, `le`, `eq`, `ne` on k-rate values |
| Logic | `and`, `or`, `b_not` |
| Branches | `kgoto`, `kcgoto`, `kngoto`, forward and backward |

Any other performance opcode is called. So is one from the table if an argument
has no number or audio type it can reach directly, such as a member of a struct. At
block sizes above 1, so are `interp`, and division and functions of audio, as described above.

Init-only opcodes still run in the interpreter at init. That covers `init`,
`xin`, `xout`, `setksmps` and i-rate maths. A UDO whose `xin` names a global has no
sample loop. With `setksmps 1` it runs compiled code one sample at a time.

Every UDO that this one calls must be defined, not just declared, and there must be
performance code to run. The sample loop shape also needs the constant
`setksmps 1`, scalar arguments and one `xout` at most.

At run time a call uses compiled code if

- the pointer checks above passed,
- the debugger is off, because it needs to step through opcodes, and
- for the sample loop, no output snapshot is active, meaning no output overlaps
  another.

## Calling opcodes

Compiled code does what the interpreter does around each opcode: set `ip->pds`,
load `perf` from the opcode struct, call it, then check the result. `perf` is
loaded every time because some opcodes replace it. That covers the calls to
other UDOs, too.

**Variables in memory.** A called opcode reads and writes its arguments through
pointers. So any local that is an argument of a called opcode stays in memory:
compiled code loads it for each use and stores each result. Everything else can
stay in a register, because no opcode can reach it. `reinit` in the body is the
exception. It runs init opcodes again, which can write any local, so then every
local stays in memory.

**Leaving early.** After each call, compiled code goes back to the engine if the
opcode

- returned an error,
- moved `ip->pds`, which is how `timout`, `loop_lt` and `turnoff` jump, or
- stopped the instance.

It first stores every register that holds a local. The interpreter then goes on
from `ip->pds->nxtp`, as it would have done, and runs the rest of that block.
Compiled code starts again at the next block. An opcode that jumps at every
sample therefore gets about the interpreter's speed.

This is also why a compiler temporary only stays in a register if no call comes
between its first and last use. Otherwise the interpreter might need it.

**Upkeep.** Opcodes can read `kcounter`, `spin` and `spout`, so code with calls
updates them for every sample. Code without calls leaves them alone, and
`run_jit_loop` adds the samples to `kcounter` at the end.

**Inputs.** Without calls, a k-rate input that the body doesn't write is loaded
once per block. With calls it is loaded for every sample, since an opcode might
change the caller's variable if that is a global.

## Compiling UDOs into their callers

With `--enable-jit-udo-inline`, a call to a UDO is replaced by the code of its body.
That saves the call itself, which costs more than the body of a short filter, and lets
the caller keep the UDO's variables in registers. It works for UDOs that call UDOs, for
any block size, and for several notes together.

**A second piece of code.** The code described so far stays as it is, with its calls.
When an instrument first plays, each piece of it is compiled again with the calls
inlined, and the result is attached to the first one. If a body turns out not to fit
after all, that call stays a call, and the translation starts again.

**Each call keeps its instance.** The init pass still makes an instance of the UDO for
each call. Its variables stay in that instance's memory, so the interpreter, `reinit` and
the plain code can take over in any block and find everything where they left it. The
code reaches them through one pointer for each call, which it gets at the start of a block.

**A check at the start of each block.** The inlined code only runs if each call is still
what it was compiled for: the same version of the UDO, called the usual way, with an
instance that has finished its init pass, and with arguments that lead to the same
variables. For a UDO that takes arguments by reference, two of them can turn out to be
one variable. The result is remembered in the call until it is set up again or its
arguments change, so most blocks only compare one pointer for each call. If the check
fails, the plain code runs.

**Arguments.** By reference, the body works on the caller's variables. By copy, an input
that the body doesn't change is also just another name for the caller's variable, and
other arguments are copied. Audio by copy brings along the samples outside the note.

**What the init pass can see.** It reads some variables that nothing has set yet in this
note. They still have what the last note with the same instance left there. Those are
always written to memory. Other variables of an inlined body need not be, if each block
sets them before it reads them. An instrument that is compiled later can call a UDO in a way
that needs more of its variables. Then the inlined code that left them out isn't used any more.

**Looking at variables.** A variable that nothing else reads isn't written to memory. So a host
that lists a UDO's variables without turning the debugger on can see old values. With the
debugger on, the interpreter runs and they are current.

**Opcodes in the body.** An opcode that has no inline code is called, and finds the engine
as if the interpreter had called the UDO. So two small C functions run around such a body.
`jit_enter` hands the caller's place in the block to the UDO's instance, moves its clock on
and makes it the current instance. `jit_leave` puts the caller's back. A body that calls nothing needs neither.
Its clock moves on later, for the whole block at once.

After each call, the code checks for an error, and whether the note was stopped or the opcode
jumped, as it does outside of bodies. Arrays, single samples and powers have their usual inline
code, and call their opcode in the unusual cases, which enters the bodies only for that call.

**Ending in the middle.** If an opcode stops the note or leaves out the rest of the body, the
compiled code is left there and then. The interpreter finishes each body, from the innermost
out, and then the UDO or instrument around them. For that, everything it can read must be in
memory at each call. This includes what `xout` names, since a body that ends early still
hands on its outputs, as they were in the block before.

**What stays a call.** UDOs with array or string arguments, opcodes that jump to a label by
themselves (`timout`, `loop_lt`), `reinit`, a sample rate or block size of their own
(`setksmps 1` is fine if the caller also runs one sample at a time), or nothing to do during
performance. Also new-style UDOs that change an argument which is a constant. A UDO that calls
itself is inlined once, with a call in its body. Code that has a `reinit` of its own inlines
nothing, as that can set up its calls anew.

**What is faster as a call.** Two kinds of UDOs are left alone for speed:

- One that goes over single samples in a loop and calls nothing, if the code around it calls
  opcodes. Each of those calls takes registers away, which the loop needs. The UDO on its own
  has them all, and is called only once per block.
- One that calls opcodes and is behind a condition, in code for blocks of one sample. The check
  at the start of the block includes calls that then don't run. That made a piece with many
  such UDOs 15% slower than without inlining, and leaving them out makes it 12% faster.

## Calling C functions

Two things in inline code call a C function, not an opcode. These calls can't
fail or jump, and they can't reach any variable. So the code still counts as having
no opcode calls, and several notes can run it together.

- **Functions** such as `sin` and `exp` call the same C library function as the
  opcode, since an approximation would give other bits. With several notes it
  runs once for each, and not for notes that a branch leaves out.
- **Division by zero** prints a warning in the interpreter, at every sample where
  it happens. Compiled code tests the divisor, and the call that warns is out of
  the way after the loop. Notes that a branch leaves out don't warn. `divka`
  never warns, so compiled code doesn't either.

**Compound assignments.** The opcodes for `+=` and the like hold a lock, so that notes on
several threads can add to one global. Compiled code calls them for globals, and for `xin`
and `xout` variables that can be the caller's. Other variables belong to one
note, so there the lock is left out. `/=` never warns about zero. The C compiler turns
`a1 /= k1` into a multiplication by the reciprocal, even for one sample, so that also stays
a call unless `k1` is a constant power of two.

**Powers.** `0^0` is an error that ends the note. Compiled code tests for it, and in
that case calls the opcode, as for arrays below. There is no test if the base or the
exponent is a constant other than zero. With the test, notes run one by one. That
includes `x ^ -1.5`, since code at init works out what the minus gives.

`2 ^ n` needs no call if `n` is a whole number from -512 to 512. Compiled code tests for
that while it runs, since `n` is mostly a variable, and then puts `n` into the exponent of the
result. `pow` is exact for those, so the bits are the same. Any other `n`, as in
`2 ^ (k/12)`, takes the test and then the call. The test costs about 1 ns or less. For
`2 ^ floor(k)`, leaving out the call saves 3 to 7 ns on the M3 Pro and about 19 on the N100.

A call can overwrite registers, so the code around it saves the ones that still
hold something that is needed. To keep that short:

- Variables get the registers that calls preserve first, for one note on arm64.
- A constant only gets a register if it is used more often than the code calls C
  functions. Otherwise each use loads it.
- A variable is not saved if it is certain to be written before it is read again. This looks
  ahead at most 400 operations, and counts a jump back, the end of the sample, or
  an operation that can fail as a read.
- On arm64, registers are saved in pairs.

## Reading and writing arrays

The array opcodes handle many cases: they grow arrays, repair missing sizes,
write to shared slices and report bad indexes. Inline code handles only the usual
one and leaves the rest to the opcode. It checks that

- the array has the number of dimensions and the element type that the code was
  compiled for,
- each index is within its dimension and the element within the allocated memory,
- for a write, no slice shares the array.

If a check fails, a piece of code after the loop stores the operands where
the opcode expects them, calls it, and loads its result. So growth, warnings and error
messages come from the opcode itself. The checks run at every access, as
any opcode can replace or resize an array.

An index is cut off toward zero with the same instruction as in the
interpreter. One that is not a number becomes 0 on arm64, and an index error on
x86-64, with the JIT on or off.

These opcodes can fail but not jump. So, unlike an opcode call, one can sit
between uses of a temporary that is only in a register, and it doesn't force
other variables into memory. After an error the
code goes back to the engine, which ends the note as it does in the interpreter.
Audio operations that were put off to share a loop run before an array access
if they write a variable. Even a local one outlives the note: the next note that uses the
same instance can read what this one left there.

An audio element is a whole block, copied with its inactive samples as the opcode
does. Writing a number to an audio element is still an opcode call.

**Single samples of audio variables.** `ain[kn]` and `aout[kn] = k1` have opcodes of their
own, and `vaget` and `vaset` do the same. As with arrays, there is inline code for the
usual case, an index within the active samples of the block. The rest is left to the
opcode. That fails for an index that is negative, even -0.5, or not a number, or past the
block. In a note that starts or ends within the block, it warns about samples outside the
note. With blocks of one sample an audio variable is a plain number to the compiler, so
there these are still calls.

## Matching the interpreter

The target is identical bits, not just close output. That is realistic because
each opcode does one rounded operation, and the compiled code will do the same
operations in the same order.

- **No fused multiply-add.** `addkk` and `mulkk` round separately, so `fmul`
  then `fadd` is correct and `fmadd` is not.
- **`a()` is not a copy.** `a.k` is `interp`, which computes
  `prev + (x - prev)` and keeps `prev` in its opcode struct. It also has a
  first-call flag and a check for non-finite values. The inline code does all
  of this and stores the state back.
- **Not a number.** `kcgoto` and `kngoto` test a stored result, so a comparison
  with NaN counts as false. The arm64 condition has to be chosen to match. On x86-64,
  `<` is compiled as `>` with the operands swapped, and `==` and `!=` also test the
  parity flag.
- **The sign of zero.** On x86-64, GCC compiles the `floor` and `ceil` opcodes to code
  that gives 0 for -0, where the C library and the processor's own instructions give -0.
  The compiler tries the opcode to see what this build does, and adds 0 if it has to.
  `x % 0` is 0, but GCC on arm64 returns the divisor for it in some of the `%` opcodes, so
  it can be -0 there. The compiler tries those too, and calls a function that does the
  same. With `-ffast-math`, GCC can also turn a -0 it knows about into 0, so the trials
  read theirs from a `volatile`.
- **Denormals.** With `-ffast-math`, a Linux program can take them for 0. The `modf` of
  glibc 2.42 and later then gives 0 for the fraction of 1e-310, and older ones give
  1e-310. The compiler tries `frac` too, and multiplies by 1 if it has to. Each thread
  has its own setting for this, so the trial turns it on. The multiplication then follows
  the thread that plays.
  Where an app on macOS turns denormals off, `x ^ y` can still differ in this way.
- **Inputs are copied for every sample.** A UDO that changes its own k-rate
  input sees the caller's value again on the next sample.
- **In-place calls.** `a1 Filter a1` shares one buffer. Read the inputs at a
  sample before writing the outputs at that sample.
- **State at the end.** Store every named local, so the interpreter, `reinit`
  and the tail see what they would have seen. Compiler temporaries, whose names
  start with `#`, can be dropped, unless `xout` names one. `xout kx*2` does, and
  the tail copies it from memory.

Csound is built with `-ffast-math`, so the interpreter's own rounding can depend
on the compiler. At larger blocks, for example, `divak` is compiled as a
multiply by the reciprocal, while the one-sample path divides. The bitwise
tests therefore compare against the same build on the same machine.

## The compiler

| File in `Engine/jit/` | Job |
| --- | --- |
| `jit.c` | Entry point and ownership |
| `jit_ir.c` | Eligibility, opcode list to IR, what stays in memory, text dump |
| `jit_voices.c` | Which notes can run together, and running them |
| `jit_counts.c` | Counts of how notes ran, for `--verbose=0x200` |
| `jit_backend.h` | What a backend provides, and what backends share |
| `jit_registers.c` | Register choice, for any processor |
| `jit_arm64.c` | IR to arm64 instructions |
| `jit_arm64_voices.c` | The same for several notes |
| `jit_arm64_code.h` | Code buffer and labels, shared by those two |
| `jit_arm64_encode.h` | Instruction encodings |
| `jit_x64.c` | IR to x86-64 instructions, for one note |
| `jit_x64_voices.c` | The same for several notes |
| `jit_x64_code.h` | Code buffer, prologue and calling conventions, shared by those two |
| `jit_x64_encode.h` | Instruction encodings for x86-64 |
| `jit_wasm.c` | IR to WebAssembly, for one note, and loading it |
| `jit_c.c` | IR to C source, for tests only |
| `jit_mem.c` | Executable memory, for all but WebAssembly |

**IR.** A flat list over numbered values: `load_input`, `store_output`,
`move`, `add`, `sub`, `mul`, `div`, `abs`, `sqrt`, `floor`, `ceil`, `round`,
`trunc`, `fraction`, `power_of_two`, `check_divisor`, `check_power`,
`function`, `finite_or`, comparisons, logic, `call`, `label`, `may_jump`,
`jump`, `jump_if` and `jump_if_not`. Audio loops add `loop_begin`, `loop_end`,
`load_audio`, `store_audio`, `splat`, `clear_edges` and `first_sample`.
`may_jump` makes no code. It records where the call before it can jump, for
the analysis. Arrays use `array_get`, `array_set`, `array_get_block`,
`array_set_block` and `array_length`, and single samples `sample_get` and
`sample_set`. Code for several notes adds `select`, `and_not` and
`jump_if_none`. Values are `cs_float`, boolean or audio.
There is no SSA form.

Each operation is marked as per-block or per-sample, taken from the rate of the
opcode it came from. With a block of 1 both run once per sample.

**Registers.** Temporaries hold a register between their first and last use. That only
works if no branch back is taken while one is needed, as other values can have the
register before its first use. So a value that a path reads after such a branch, without
writing it again, is no temporary. Named
locals and constants keep one for the whole loop. If there are too few, the
ones used least are loaded and stored around each use instead, and constants are
read from a table after the code. On arm64 there are 29 registers to give out, and three
more are scratch. In code with calls, only `d8` to `d15` can hold values for the
whole loop, because a call can overwrite the others.

On x86-64 there are 13 for numbers and 8 for the rest, plus the scratch ones. A call on
Linux can overwrite all of the 13, so in code with opcode calls every named local is loaded and
stored around its use. Windows does the same, since keeping them wasn't faster. The code
needs only SSE2, which every x86-64 processor has, except for rounding. That needs SSE4.1,
which came in 2008. Without it, code that rounds is left to the interpreter.

**Calls on x86-64 Windows.** The instructions are the same as on Linux, but not the rules for calls.
Tables at the top of `jit_x64_code.h` have the differences:

- Arguments are in other registers, and a caller leaves 32 bytes of stack for the function
  it calls to use.
- Calls preserve `rsi`, `rdi` and all 128 bits of `xmm6` to `xmm15` too. The code saves
  those of them that it uses. The scratch registers are `xmm3` to `xmm5`, which need no
  saving.
- The stack pointer stays where the start of the function puts it. Room for the
  registers that are saved around a call is part of that. This is for errors, as follows.

So code that is added to the x86-64 backend has to follow these rules:

- Don't push, pop or move the stack pointer. Only `put_saves` does, at the start and end. To
  save registers around a call, use `put_registers`, which does what each system allows. In
  code for several notes, `put_live` does that.
- Go through the stack page by page, as `put_saves` does. Windows only maps a page of it when
  the one before has been used, and code for several notes can need more than one.
- Name the arguments of a function `FIRST`, `SECOND` and `THIRD`, not by their registers.
- Don't call anything `small`, `near`, `far`, `min` or `max`. Windows headers define macros
  with these names.

**Calls on arm64 Windows.** The rules for calls are those of Linux, and `x18` belongs to the
system there too. There is one difference. Windows has to undo any function that calls
another, so every function gets a stack frame with the caller's `x29` and `x30`, where on
other systems only code with opcode calls does. `x29` then stays at the frame, so the stack
pointer can move after that. `put_unwind` describes `put_saves` instruction by instruction, so
the two have to change together. Code for several notes also touches its stack once, before it
calls anything, for the reason above.

**Errors on Windows.** `csoundLongJmp` can leave an opcode through the compiled code that
called it. On 64-bit Windows, `longjmp` undoes each function on the way, and has to
know how each one uses the stack. So the code of a function ends with its `UNWIND_INFO`, or
on arm64 its `.xdata` record, and
`jit_mem.c` registers a table of the functions with `RtlAddFunctionTable`. Before it
frees the memory, it takes the table out again. **Without the table, most jumps still work.**
Whether they do depends on what happens to be on the stack, and if one doesn't, the process
dies. So a test checks the data itself: from inside a call, it undoes the compiled code and
compares all registers with what the caller had.

**Long code.** On arm64 a conditional branch reaches 1 MB. If any branch would have to go
further, that piece of code is dropped, and the rest are kept. About 1,500 calls to
`sin` in one UDO are enough to lose the code for 8 notes. Branches on x86-64 reach 2 GB.

**WebAssembly.** There are no registers to choose: each value that needn't stay in memory
gets a local variable, and the browser does the rest. There is no executable memory either.
`jit_wasm.c` writes a whole module, and `jit-host.js` in the browser package compiles it and puts its
functions next to each other in Csound's function table. A function pointer is a number in
that table, so Csound calls compiled code like any other. When Csound frees the code, its places are
emptied and used again. The table never shrinks, and plugins get places after those.

- Loading happens at once, on the thread that compiles the orchestra. If the browser refuses
  the module, Csound interprets.
- There are no jumps to labels, only out of blocks and back to the start of loops.
  `find_scopes` finds where those go. A `goto` into the middle of a loop has no such form,
  so that UDO is interpreted.
- Converting NaN or a large number to an integer has a defined result here, not that of
  other processors. As elsewhere, the opcode itself handles such indexes.
- The browser build without threads can't return from `csoundLongJmp`, with or without the
  JIT. An opcode that uses it stops Csound.
- With threads, each has a function table of its own, so the code would have to be loaded in
  all of them. CMake refuses `USE_JIT` there, and in the build for the command line.

**The loop for the filter.** This leaves out the `interp` checks for the first
call and for non-finite values:

```text
; x9 = ain   x10 = output   x3 = sample   x4 = end
; d1 = klow  d2 = kband  d3 = prev  d16 = kf  d17 = kq  d18 = 4.0
loop: ldr   d0, [x9, x3, lsl #3]
      fmul  d4, d16, d2
      fadd  d1, d1, d4
      fsub  d5, d0, d1
      fmul  d6, d17, d2
      fsub  d5, d5, d6
      fmul  d4, d16, d5
      fadd  d2, d2, d4
      fcmp  d2, d18
      b.le  L1               ; also taken for NaN
      fmov  d2, d18
L1:   fsub  d7, d1, d3
      fadd  d7, d3, d7
      fmov  d3, d1
      str   d7, [x10, x3, lsl #3]
      add   x3, x3, #1
      cmp   x3, x4
      b.lo  loop
```

**The C backend** is the reference. Tests build its output with
`-ffp-contract=off` and compare it with the interpreter and the machine code. When
results differ, that shows whether the IR or the encoder is wrong. It is also a
starting point for iOS and ahead-of-time export.

**Executable memory.** On macOS, allocate with `MAP_JIT`, switch write access with
`pthread_jit_write_protect_np`, and call `sys_icache_invalidate` before use. On
Linux, write the code to ordinary memory and then make it executable and read-only
with `mprotect`. On Windows, `VirtualAlloc` and `VirtualProtect` do the same. A process
that forbids code made at run time makes these fail. If any step fails, discard the code
and interpret, with no error
to the user.

On macOS, an app that uses the hardened runtime needs
`com.apple.security.cs.allow-jit`. Without it the JIT interprets. The code asks for the
entitlement first, because `mmap` can succeed without it once the app has loaded a
library that doesn't use the hardened runtime. macOS then ends the process when the
code is written. `allow-unsigned-executable-memory` and
`disable-executable-page-protection` also allow it.

An app with `com.apple.security.cs.jit-write-allowlist` always interprets. It may only write
code from callbacks that it lists, and macOS ends the process if it calls
`pthread_jit_write_protect_np`, even without the hardened runtime. Using callbacks isn't
supported yet.

When another app loads the library, that app's entitlements count, not Csound's. For the
`csound` command, CMake writes `csound.entitlements` in the build directory, with
`allow-jit` only if `USE_JIT` is on, and the installer is signed with that file.

**Universal macOS builds,** such as the installer, have an arm64 and an Intel half. CMake
defines `USE_JIT` for the arm64 half only. The Intel half has no JIT code: it takes
`--enable-jit` as an unknown option, warns, and interprets. An Intel-only build refuses
`USE_JIT`. macOS 27 no longer runs on Intel Macs, so a backend for them isn't planned. The
installer test runs a UDO in the arm64 half, and in the Intel half if the Mac can run it.

## Turning it on

- `USE_JIT`, a CMake option, off by default. It needs double precision, and arm64
  macOS (alone or in a universal build), arm64 or x86-64 with Linux or Windows, or
  the browser build without threads. On Windows
  it needs Visual Studio. MinGW and 32-bit Windows are not supported. CMake picks the backend.
  For browsers, use `nix-build platform/wasm-wasi/src/csound.nix --argstr moduleKind browser
  --arg useJit true`. The published npm package has no JIT.
- `--enable-jit`, a command-line option, off by default.
- `--enable-jit-udo-inline`, a command-line option, off by default. It turns the JIT on,
  and compiles UDOs into the code that calls them.
- `--verbose=0x200` also prints, for each shape of a UDO, whether it was compiled
  or the first reason it was not, plus its IR. It also says whether an instrument's
  notes can run together, or which opcode prevents it.

With the same `--verbose=0x200`, Csound counts how notes ran and prints it at the
end of the performance. A note counts once for each control period:

```text
JIT count instr 1: 3563 note blocks, 2813 together
JIT count instr 1: UDO calls run by 8: 0, by 4: 1500, by 2: 750, alone: 563
JIT count instr 1: 750 alone, there was no other note
JIT count instr 2: 750 note blocks, 0 together
JIT count instr 2: 750 alone, it cannot run with others
JIT count instr 2: Clip cannot be shared (it calls limit.k, portk)
```

If notes that ran alone were next to another note of their instrument, it says how
many. That is the most that running together could gain. Notes are not counted with
`-j`.

## Tests

1. **Encoder:** compare each instruction form with bytes from the system
   assembler.
2. **Same output:** run each case interpreted, through C and as machine code, and
   compare bits and the number of warnings about division by zero. Cover blocks of 1, 2, 7, 64 and more, on every call path.
3. **Engine behaviour:** notes that start and end inside a block, overlapping
   notes, `reinit`, `turnoff`, ties, in-place calls, NaN and infinity, and
   redefining a UDO while a note plays.
4. **Calls:** opcodes with state, globals and p-fields, jumps and loops, errors,
   an opcode that stops its own note, `reinit` in the body, nested and recursive
   UDOs, input and output channels, and more values than registers.
5. **Fallback:** the main rejection reasons, code too long for its branches, the
   debugger, and executable memory forced to fail.
6. **Random UDOs and instruments:** generate bodies with a fixed seed for each
   shape, with and without calls, old and new style, and compare bits.
7. **Aliasing:** the same variable passed twice, outputs into inputs, a global
   passed as an argument, and a global that `xin` writes.
8. **Instruments:** every loop that performs them, tied and reused notes,
   redefinition while a note plays, `-j`, and the debugger.
9. **Several notes:** 1 to 131 notes, notes that take different branches or start,
   end and fail at different times, globals and tables that rule grouping out,
   plugin opcodes with the names of built-in ones, and random UDOs.
10. **Counts:** every number and reason that the report can give.
11. **Arrays:** each kind of element and index, arrays that grow, shrink or are shared
    with a slice, and errors, with their messages. The tests count how often
    the opcodes themselves run, so a check that always fails shows up.
12. **UDOs compiled into their callers:** the same comparison with this on, and with notes
    that go back and forth between it and the plain code in each block. Calls with one
    variable twice, notes that use an instance again, redefinition, init passes that skip
    a call, and random UDOs that call each other, or whose blocks run in another order than
    they are written. The tests also compare how many blocks
    each instance has counted. In the bodies, two test opcodes report what they can see of the
    engine, and end the body in each way there is. To find gaps, 77 bugs were planted in
    the code above one at a time.
13. **Calls:** a caller with known values in every register that calls preserve, and
    an opcode that overwrites everything else, including the stack that Windows sets aside
    for it. The calls are in a UDO, and in one compiled into its caller. On Windows, the
    unwind data too. Of 16 bugs planted in the Windows code, the tests catch all. The same is
    done for 2, 4 and 8 notes that run together, with up to some pages of stack, and for the
    parts of the instrument around that call. Of 40 bugs planted in the code for several
    notes, the tests catch 33. The others can't change the output, since they repeat work or
    are in the handling of true values that such code never writes back.
    Of 11 bugs planted in the arm64 Windows code, the tests catch 9. One of the others is where
    the record says that a function starts to return, which only matters if it is interrupted
    there. The other is not touching the stack in order, which only matters if none of the
    code before went as deep.
14. **WebAssembly:** `tests/c/jit_wasm/` builds the tests above for WebAssembly and runs them in
    Node.js. Those that need generated C, notes that run together or `csoundLongJmp` are
    skipped there. Programs with random gotos cover the blocks and loops. Of 21 bugs planted in
    the code, the tests catch 17. Two of the others make no difference in this build, and two are
    guards against states that no test reaches. The WASM workflow runs these through
    `platform/wasm-wasi/src/csound-jit-tests.nix`. The browser package has a unit test for
    `jit-host.js`.
15. **Existing suites:** run them with the option on and off, and compare the
   samples that every test file renders.

## Continue or stop

These were the tests for going on to step 2. The results above meet them.

- Output is bit-identical in every test above.
- The filter costs 9.3 ns or less on the M3 Pro. That is 5 times faster than
  the interpreter and within 1.35 times of C.
- Compiling the filter takes under 1 ms.
- With the option off, existing benchmarks don't change beyond noise.

Stop, or fall back to exporting C, if exact output needs many special cases or
if the speed target is missed after checking the generated loop against clang's.

## Open questions

- `-ffast-math` lets the interpreter's rounding vary between builds. Do we want
  exact matching as a lasting promise, or only as a test for now?

## Engine bugs found along the way

Both are in the interpreter, with the compiler off. They are not fixed on this
branch, and belong in changes of their own.

- **`turnoff` in a subinstrument crashes.** `subinstr` in `Engine/udo.c` sets the
  subinstrument's `pds` to NULL before each opcode, and `turnoff` follows it.
  Reproduce with an instrument that calls `turnoff` after a few cycles, run by
  `subinstr`. Compiled code sets `pds`, so it hides the crash.
- **Instances run by `perf` with a local `setksmps` write audio to the wrong
  place.** `perf_instance` in `OOps/inst_ops.c` moves `spout` on by
  `nchnls * ksmps` for each local block. It should be `ksmps`, and `inchnls *
  ksmps` for `spin`, as in `kperf_run_instance`. With `setksmps 8` and two
  channels, half of each block is silent and left leaks into right.
