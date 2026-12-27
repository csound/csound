# Native UDO compiler: spike design

Status: the spike is implemented, experimental and off by default. The later steps
are plans. Written 26 December 2026 against `b1896aea6`.

Csound turns some UDOs into machine code itself, without LLVM, clang or
any other compiler at run time. The spike covers UDOs that use `setksmps 1`, on
arm64 macOS. Everything else keeps running in the interpreter. The feature is
off by default.

The spike answers one question: can a small in-tree code generator get most of
the speed of compiled C while matching the interpreter exactly?

## Results

Apple M3 Pro, the filter described below, ns per voice-sample. Each range is the
fastest to slowest of five runs of four voices.

| `ksmps` | Interpreter | Native |
| ---: | ---: | ---: |
| 10 | 38.8 to 41.5 | 4.4 to 4.7 |
| 64 | 39.0 to 42.0 | 5.3 to 5.6 |
| 128 | 37.8 to 39.9 | 5.4 to 5.5 |

At 64 that is about 7 times faster. The same filter in C took 6.1 to 6.2 in the
same session. Native code can win here because clang turned the clamp into a
conditional select, which every sample waits for, while ours branches and this
test never takes the clamp. Don't expect it to beat clang in general.

Compiling costs about 16 microseconds per UDO. Output is bit-identical to the
interpreter in every test, including 400 random UDOs.

**What the spike doesn't show:** few existing UDOs qualify. Of the UDOs in the
command-line test files that use `setksmps 1`, 11 compiled. Most others call an
opcode that has no native version, which is what step 2 is for. These are test
files, so they say little about real pieces.

## Where this is going

The finished compiler should accept any UDO or instrument, at any `ksmps`,
whatever opcodes it uses. The spike's limits are there to keep the first test
small. They are not requirements of the design.

| Spike limit | Intended design |
| --- | --- |
| `setksmps 1` only | Any block size, with or without `setksmps` |
| One unsupported opcode rejects the UDO | Compiled code calls that opcode's normal `perf` function |
| UDOs only | Whole instruments too |
| Scalar locals and constants only | Globals and p-fields too; other types at least through opcode calls |
| No register spilling | Spill to the stack when registers run out |
| arm64 macOS | Other platforms through new backends |

The planned order is:

1. **Spike:** `setksmps 1`, supported opcodes only.
2. **Mixed code:** call any other opcode from compiled code. Around each call,
   save registers, sync variables with memory, set `ip->pds`, and check for
   errors, jumps and a note that turned off.
3. **Any block size, for all UDOs:** group neighbouring a-rate operations into
   shared loops, without changing the order that k-rate code sees. Handle notes
   that start or end inside a block, use SIMD for a-rate loops, and cover the
   by-copy and by-reference call paths.
4. **Whole instruments:** hook into the main performance loop.
5. **Several voices together with SIMD.** This is the largest possible gain and
   the main reason to own the code generator.

After step 2, per-sample versions of more opcodes, such as variable division,
`tanh`, tables and oscillators, are speed improvements that can come in any
order. So can the x86-64 and WebAssembly backends.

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
    A[Resolved opcode chain] --> B{Every opcode supported?}
    B -- yes --> D[IR] --> E[Fixed registers] --> F[arm64 code]
  end
  subgraph P[Every block]
    G[useropcd_local_ksmps] --> H{Code available and call eligible?}
    H -- yes --> I[Compiled loop]
    H -- no --> J[Interpreter loop]
    I --> K[Existing tail: zero fill, k-rate outputs]
    J --> K
  end
  B -- no --> J
  F --> I
```

## Hooking into the engine

### The branch goes inside `useropcd_local_ksmps`

The existing function (`Engine/udo.c:2849`) keeps its setup and its tail. Only
the sample loop between them gets an alternative:

```c
if (!run_native_udo(csound, p, start, g_ksmps))
do {
  /* today's loop */
} while (...);
```

We must not put a new function in `h.perf`. `udo_callee` recognises UDO calls by
comparing `h.perf` with the known functions, and uses that to advance clocks for
skipped cycles. A new pointer there would be silently missed.

Keeping the setup and tail also settles sample accuracy. At a local block of 1,
the outer loop already handles note starts and ends through its bounds, and the
tail clears the inactive samples. Compiled code only sees a start and an end.

### Compile from the template, not from a running note

The input is the `INSTRTXT` opcode list with its resolved `OENTRY` pointers.
Local variables are at `lclbas + memBlockIndex`, which is the same for every
instance, and `INSDS` stores `lclbas`. So one piece of code serves all
instances, and it can exist before the first note.

### Ownership

`OPCODINFO` (`H/cs_internal.h`), which is private, holds a list of code entries.
Each one belongs to a single template, because variable offsets differ between
definitions. A call only uses code whose template matches its own, so a note that
is still playing an old definition keeps its old code after a live recompile.
`free_instrtxt` frees a template's code with it. No public struct changes.

### Which thread compiles

Variable offsets are only final after `instr_prep` and
`csoundRecalculateVarPoolMemory`, so compilation follows them. On a live recompile
that is part of merging the new definitions, which can happen on the audio thread
for an asynchronous compile. At about 16 microseconds per UDO this is small, but it
includes a system call to map memory. Before this is more than an experiment, move
it to the compiling thread, which means settling the offsets before the merge.

## What the spike can compile

A UDO is compiled only if every performance opcode is in this list. One
unsupported opcode sends the whole UDO to the interpreter. Match on the `perf`
function pointer, as `copy_perf_pair` does, not on opcode names.

| Group | Functions |
| --- | --- |
| Arithmetic | `addkk`, `subkk`, `mulkk`, and the `ak`, `ka`, `aa` forms |
| Division | by a non-zero constant only |
| Assignment | `assign`, `minit`, `laassign`, `gaassign` with one value |
| Rate conversion | `downsamp`, `upsamp`, `interp` |
| Comparison | `gt`, `ge`, `lt`, `le`, `eq`, `ne` on k-rate values |
| Logic | `and`, `or`, `b_not` |
| Branches | `kgoto`, `kcgoto`, `kngoto`, forward only |

Init-only opcodes need no support, since they still run in the interpreter at
init. That covers `init`, `xin`, `xout`, `setksmps` and i-rate maths.

Other requirements when compiling:

- `setksmps` has the constant value 1.
- Every argument is a scalar local or a constant. No globals, p-fields, arrays,
  strings or structs in performance code.
- The live values fit in 31 floating-point registers, and constants count. One more
  is kept as scratch. If not, interpret. The
  spike has no spilling.

And for each call:

- The local block is 1, and the parent's is larger. Local and parent sample
  rates are equal, which is already the condition for this function.
- No output snapshot is active, meaning no output overlaps another.
- The debugger is off, because it needs to step through opcodes.

A parent block of 1 takes `useropcd_pass_by_copy` and stays interpreted. That
is part of step 3.

## Matching the interpreter

The target is identical bits, not just close output. That is realistic because
each opcode does one rounded operation, and the compiled code will do the same
operations in the same order.

- **No fused multiply-add.** `addkk` and `mulkk` round separately, so `fmul`
  then `fadd` is correct and `fmadd` is not.
- **`a()` is not a copy.** `a.k` is `interp`, which computes
  `prev + (x - prev)` and keeps `prev` in its opcode struct. It also has a
  first-call flag and a check for non-finite values. The kernel must do all of
  this and store the state back.
- **Not a number.** `kcgoto` and `kngoto` test a stored result, so a comparison
  with NaN counts as false. The arm64 condition has to be chosen to match.
- **Inputs are copied for every sample.** A UDO that changes its own k-rate
  input sees the caller's value again on the next sample.
- **In-place calls.** `a1 Filter a1` shares one buffer. Read the inputs at a
  sample before writing the outputs at that sample.
- **State at the end.** Store every named local, so the interpreter, `reinit`
  and the tail see what they would have seen. Compiler temporaries, whose names
  start with `#`, can be dropped.

Csound is built with `-ffast-math`, so the interpreter's own rounding can depend
on the compiler. At larger blocks, for example, `divak` is compiled as a
multiply by the reciprocal. The one-sample path used here divides. The bitwise
tests therefore compare against the same build on the same machine.

## The compiler

| File in `Engine/native/` | Job |
| --- | --- |
| `native_udo.c` | Entry point and ownership |
| `native_ir.c` | Eligibility, opcode list to IR, text dump |
| `native_arm64.c` | IR to arm64 instructions, register choice |
| `native_arm64_encode.h` | Instruction encodings |
| `native_c.c` | IR to C source, for tests only |
| `native_mem.c` | Executable memory |

**IR.** A flat list over numbered values: `load_input`, `store_output`, `move`,
`add`, `sub`, `mul`, `div`, `finite_or`, comparisons, logic, `label`, `jump`,
`jump_if` and `jump_if_not`. Values are `cs_float` or boolean. There is no SSA form.

Each operation is marked as per-block or per-sample, taken from the rate of the
opcode it came from. With `setksmps 1` both run once per sample, so the spike
only records the mark and prints it in the text dump. Larger blocks need it to
decide what goes inside a sample loop, and adding it later would mean reworking
the IR.

**Registers.** Each named local, constant and input keeps one register for the
whole loop. Temporaries take whatever is free between their first and last use.
Only `d8` to `d15` need saving, because the code makes no calls.

**The loop for the filter.** This leaves out the `interp` guards for the first
call and for non-finite values:

```text
; x9 = ain   x10 = output   x2 = sample   x3 = end
; d1 = klow  d2 = kband  d3 = prev  d16 = kf  d17 = kq  d18 = 4.0
loop: ldr   d0, [x9, x2, lsl #3]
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
      str   d7, [x10, x2, lsl #3]
      add   x2, x2, #1
      cmp   x2, x3
      b.lo  loop
```

**The C backend** is the reference. Tests build its output with
`-ffp-contract=off` and compare it with the interpreter and the arm64 code. When
results differ, that shows whether the IR or the encoder is wrong. It is also a
starting point for iOS and ahead-of-time export.

**Executable memory.** Allocate with `MAP_JIT`, switch write access with
`pthread_jit_write_protect_np`, and call `sys_icache_invalidate` before use. If
any step fails, discard the code and interpret, with no error to the user.

An app using the hardened runtime needs `com.apple.security.cs.allow-jit`.
`platform/osx/csound.entitlements` does not have it. When another app loads the
library, that app's entitlements count, not Csound's. The spike runs from local
builds, so leave the entitlement decision until after it.

## Turning it on

- `USE_NATIVE_UDO`, a CMake option, off by default. It needs arm64 macOS and
  double precision.
- `--native-udo`, a command-line option, off by default.
- `--verbose=0x200` also prints, for each UDO, whether it was compiled or the
  first reason it was not, plus its IR.

## Tests

1. **Encoder:** compare each instruction form with bytes from the system
   assembler.
2. **Same output:** run each case interpreted, through C and through arm64, and
   compare bits. Cover parent blocks of 2, 10, 64 and 128.
3. **Engine behaviour:** notes that start and end inside a block, overlapping
   notes, `reinit`, `turnoff`, ties, in-place calls, NaN and infinity, and
   redefining a UDO while a note plays.
4. **Fallback:** the main rejection reasons, the debugger, and executable
   memory forced to fail.
5. **Random UDOs:** generate bodies from the supported opcodes with a fixed
   seed and compare bits.
6. **Existing suites:** run them with the option on and off.

## Continue or stop

These were the tests for going on to step 2. The results above meet them.

- Output is bit-identical in every test above.
- The filter costs 9.3 ns or less on the M3 Pro. That is 5 times faster than
  the interpreter and within 1.35 times of C.
- Compiling the filter takes under 1 ms.
- With the option off, existing benchmarks don't change beyond noise.

Stop, or fall back to exporting C, if exact output needs many special cases or
if the speed target is missed after checking the generated loop against clang's.

## Order of work in the spike

1. Eligibility check and IR with a text dump. No behaviour change.
2. C backend and the comparison tests. This proves the IR.
3. arm64 encoder and executable memory, tested without the engine.
4. The branch in `useropcd_local_ksmps`, then engine tests and timing.

## Open questions

- `-ffast-math` lets the interpreter's rounding vary between builds. Do we want
  exact matching as a lasting promise, or only as a test for the spike?
- Should released macOS builds carry the `allow-jit` entitlement?
