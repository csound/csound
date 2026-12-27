# Native UDO compiler

Status: steps 1 and 2 below are implemented, experimental and off by default. The
later steps are plans. Written 26 December 2026 against `b1896aea6`.

Csound turns some UDOs into machine code itself, without LLVM, clang or
any other compiler at run time. It covers UDOs that use `setksmps 1`, on arm64
macOS. Everything else keeps running in the interpreter.

Step 1, the spike, asked whether a small in-tree code generator can get most of
the speed of compiled C while matching the interpreter exactly. It can. Step 2
lets a compiled UDO use any opcode, by calling the ones that have no native
version.

## Results

Apple M3 Pro, the filter described below, ns per voice-sample. Each range is the
fastest to slowest of five runs of four voices.

| `ksmps` | Interpreter | Native |
| ---: | ---: | ---: |
| 10 | 37.7 to 38.8 | 5.1 to 5.4 |
| 64 | 36.9 to 40.6 | 5.4 |
| 128 | 35.2 to 36.0 | 5.0 to 5.2 |

At 64 that is about 7 times faster. The same filter in C took 6.1 to 6.2 in an
earlier session. Native code can win here because clang turned the clamp into a
conditional select, which every sample waits for, while ours branches and this
test never takes the clamp. Don't expect it to beat clang in general.

Output is bit-identical to the interpreter in every test, including 800 random
UDOs, half of them with opcode calls.

UDOs that call opcodes gain less, because the calls themselves still cost the
same. At `ksmps` 64, two sets of five runs:

| UDO body | Interpreter | Native | Faster |
| --- | ---: | ---: | ---: |
| Filter with `tanh` instead of the clamp: 1 call | 33.1 to 35.0 | 12.4 to 14.2 | 2.6 times |
| That, plus `portk`, a division and a global: 4 calls | 48.7 to 51.0 | 17.0 to 19.4 | 2.8 times |
| Two `tone`, `atone`, `dcblock`: 4 calls, nothing else | 21.4 to 22.6 | 10.4 to 10.7 | 2.1 times |

The last one gains because the calls skip the interpreter's own work for each
sample, such as copying inputs and outputs.

Compiling the filter costs about 8 microseconds.

Of the UDOs in the command-line test files that use `setksmps 1`, 57 now compile.
With the spike it was 11. The rest have array or struct arguments, or more than
one `xout`. These are test files, so they say little about real pieces.

## Where this is going

The finished compiler should accept any UDO or instrument, at any `ksmps`,
whatever opcodes it uses. Today's limits are there to keep the first steps
small. They are not requirements of the design.

| Limit today | Intended design |
| --- | --- |
| `setksmps 1` only | Any block size, with or without `setksmps` |
| UDOs only | Whole instruments too |
| Scalar inputs and outputs, one `xout` | Any argument types |
| Globals and p-fields only through opcode calls | Read and written directly |
| arm64 macOS | Other platforms through new backends |

The planned order is:

1. **Spike (done):** `setksmps 1`, supported opcodes only.
2. **Mixed code (done):** call any other opcode from compiled code.
3. **Any block size, for all UDOs:** group neighbouring a-rate operations into
   shared loops, without changing the order that k-rate code sees. Handle notes
   that start or end inside a block, use SIMD for a-rate loops, and cover the
   by-copy and by-reference call paths.
4. **Whole instruments:** hook into the main performance loop.
5. **Several voices together with SIMD.** This is the largest possible gain and
   the main reason to own the code generator.

Per-sample versions of more opcodes, such as variable division,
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
    A[Resolved opcode chain] --> B{setksmps 1, scalar arguments?}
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

## Hooking into the engine

### The branch goes inside `useropcd_local_ksmps`

The existing function (`Engine/udo.c:2849`) keeps its setup and its tail. Only
the sample loop between them gets an alternative:

```c
do {
  if (native != NULL) {
    status = run_native_udo(csound, p, native, &ofs, g_ksmps, &error);
    if (status == NATIVE_UDO_DONE) break;
    native = NULL;             /* the interpreter finishes this block */
    opstart = /* the opcode to go on from */;
    goto run_chain;
  }
  /* today's loop, which has the run_chain label in it */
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
for an asynchronous compile. At about 8 microseconds for the filter this is small, but it
includes a system call to map memory. Before this is more than an experiment, move
it to the compiling thread, which means settling the offsets before the merge.

## What compiles

These have native versions. Match on the `perf` function pointer, as
`copy_perf_pair` does, not on opcode names.

| Group | Functions |
| --- | --- |
| Arithmetic | `addkk`, `subkk`, `mulkk`, and the `ak`, `ka`, `aa` forms |
| Division | by a non-zero constant only |
| Assignment | `assign`, `minit`, `laassign`, `gaassign` with one value |
| Rate conversion | `downsamp`, `upsamp`, `interp` |
| Comparison | `gt`, `ge`, `lt`, `le`, `eq`, `ne` on k-rate values |
| Logic | `and`, `or`, `b_not` |
| Branches | `kgoto`, `kcgoto`, `kngoto`, forward and backward |

Any other performance opcode is called. So is one from the table if an argument
is not a scalar local or a constant, such as a global or a p-field.

Init-only opcodes still run in the interpreter at init. That covers `init`,
`xin`, `xout`, `setksmps` and i-rate maths.

The UDO as a whole must meet these conditions:

- `setksmps` has the constant value 1.
- Inputs and outputs are scalar numbers, and there is one `xout` at most.
- Every UDO it calls is defined, not just declared.

And for each call:

- The local block is 1, and the parent's is larger. Local and parent sample
  rates are equal, which is already the condition for this function.
- No output snapshot is active, meaning no output overlaps another.
- The debugger is off, because it needs to step through opcodes.

A parent block of 1 takes `useropcd_pass_by_copy` and stays interpreted. That
is part of step 3.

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
`run_native_udo` adds the samples to `kcounter` at the end.

**Inputs.** Without calls, a k-rate input that the body doesn't write is loaded
once per block. With calls it is loaded for every sample, since an opcode might
change the caller's variable if that is a global.

## Matching the interpreter

The target is identical bits, not just close output. That is realistic because
each opcode does one rounded operation, and the compiled code will do the same
operations in the same order.

- **No fused multiply-add.** `addkk` and `mulkk` round separately, so `fmul`
  then `fadd` is correct and `fmadd` is not.
- **`a()` is not a copy.** `a.k` is `interp`, which computes
  `prev + (x - prev)` and keeps `prev` in its opcode struct. It also has a
  first-call flag and a check for non-finite values. The native version does all
  of this and stores the state back.
- **Not a number.** `kcgoto` and `kngoto` test a stored result, so a comparison
  with NaN counts as false. The arm64 condition has to be chosen to match.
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
multiply by the reciprocal. The one-sample path used here divides. The bitwise
tests therefore compare against the same build on the same machine.

## The compiler

| File in `Engine/native/` | Job |
| --- | --- |
| `native_udo.c` | Entry point and ownership |
| `native_ir.c` | Eligibility, opcode list to IR, what stays in memory, text dump |
| `native_arm64.c` | IR to arm64 instructions, register choice |
| `native_arm64_encode.h` | Instruction encodings |
| `native_c.c` | IR to C source, for tests only |
| `native_mem.c` | Executable memory |

**IR.** A flat list over numbered values: `load_input`, `store_output`, `move`,
`add`, `sub`, `mul`, `div`, `finite_or`, comparisons, logic, `call`, `label`,
`may_jump`, `jump`, `jump_if` and `jump_if_not`. `may_jump` makes no code. It
records where the call before it can jump, for the analysis. Values are `cs_float` or boolean. There is no SSA form.

Each operation is marked as per-block or per-sample, taken from the rate of the
opcode it came from. With `setksmps 1` both run once per sample, so for
now it only records the mark and prints it in the text dump. Larger blocks need it to
decide what goes inside a sample loop, and adding it later would mean reworking
the IR.

**Registers.** Temporaries hold a register between their first and last use. Named
locals and constants keep one for the whole loop. If there are too few, the
ones used least are loaded and stored around each use instead, and constants are
read from a table after the code. There are 29 registers to give out, and three
more are scratch. In code with calls, only `d8` to `d15` can hold values for the
whole loop, because a call can overwrite the others.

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
`-ffp-contract=off` and compare it with the interpreter and the arm64 code. When
results differ, that shows whether the IR or the encoder is wrong. It is also a
starting point for iOS and ahead-of-time export.

**Executable memory.** Allocate with `MAP_JIT`, switch write access with
`pthread_jit_write_protect_np`, and call `sys_icache_invalidate` before use. If
any step fails, discard the code and interpret, with no error to the user.

An app using the hardened runtime needs `com.apple.security.cs.allow-jit`.
`platform/osx/csound.entitlements` does not have it. When another app loads the
library, that app's entitlements count, not Csound's. For now it runs from local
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
4. **Calls:** opcodes with state, globals and p-fields, jumps and loops, errors,
   an opcode that stops its own note, `reinit` in the body, nested and recursive
   UDOs, input and output channels, and more values than registers.
5. **Fallback:** the main rejection reasons, the debugger, and executable
   memory forced to fail.
6. **Random UDOs:** generate bodies with a fixed seed, with and without calls,
   and compare bits.
7. **Existing suites:** run them with the option on and off.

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
- Should released macOS builds carry the `allow-jit` entitlement?
