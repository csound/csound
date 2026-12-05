"""Measure expression-argument parsing or compilation in a built Csound library.

Example (use identical build flags and run before/after in separate processes):
  python3 tests/benchmarks/compile_expression_args.py --library /path/to/libcsound.so

Construction, common engine setup, tree deletion, and destruction are untimed.
This synthetic workload measures compile latency, not audio performance.
Nesting fillarray in lenarray prevents statement rewriting from bypassing
expression-argument expansion. Use --source to measure an existing orchestra.
For cold and warm parsing on the same engine, add --reuse-engine --phase parse.
"""
import argparse
import ctypes
from itertools import repeat
import json
import platform
import hashlib
from pathlib import Path
import statistics
import time

from optimizer_bench import optimizer_options


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--library", type=Path, required=True)
    parser.add_argument("--passes", type=int,
                        help="optional optimizer mask; omit for older reference libraries")
    parser.add_argument("--source", type=Path,
                        help="measure this orchestra instead of generated expressions")
    parser.add_argument("--phase", choices=("parse", "compile"), default="compile")
    parser.add_argument("--kind", choices=("literals", "expressions", "nested"),
                        default="expressions")
    parser.add_argument("--arguments", type=int, nargs="+", default=[8, 64, 256, 1024])
    parser.add_argument("--instruments", type=int, default=8)
    parser.add_argument("--repeats", type=int, default=21)
    parser.add_argument("--warmups", type=int, default=3)
    parser.add_argument("--reuse-engine", action="store_true",
                        help="record the first call as cold_ms, then reuse that engine")
    args = parser.parse_args()
    if args.passes is not None:
        try:
            optimizer_options(args.passes)
        except ValueError as error:
            parser.error(str(error))
    if (not all(0 < count < 1999 for count in args.arguments) or
            args.instruments < 1 or args.repeats < 1 or args.warmups < 0):
        parser.error("counts must be positive, arguments < 1999, warmups >= 0")

    lib = ctypes.CDLL(str(args.library.resolve()))
    signatures = {
        "csoundQueryGlobalVariable": ([ctypes.c_void_p, ctypes.c_char_p], ctypes.POINTER(ctypes.c_int32)),
        "csoundCreate": ([ctypes.c_void_p, ctypes.c_char_p], ctypes.c_void_p),
        "csoundDestroy": ([ctypes.c_void_p], None),
        "csoundSetOption": ([ctypes.c_void_p, ctypes.c_char_p], ctypes.c_int),
        "csoundCreateMessageBuffer": ([ctypes.c_void_p, ctypes.c_int], None),
        "csoundGetFirstMessage": ([ctypes.c_void_p], ctypes.c_char_p),
        "csoundDestroyMessageBuffer": ([ctypes.c_void_p], None),
        "csoundCompileOrc": ([ctypes.c_void_p, ctypes.c_char_p, ctypes.c_int], ctypes.c_int),
        "csoundParseOrc": ([ctypes.c_void_p, ctypes.c_char_p], ctypes.c_void_p),
        "csoundDeleteTree": ([ctypes.c_void_p, ctypes.c_void_p], None),
    }
    for name, (parameters, result) in signatures.items():
        function = getattr(lib, name)
        function.argtypes, function.restype = parameters, result

    results = []
    for count in ([None] if args.source else args.arguments):
        values = []
        for index in range(count or 0):
            value = str(index) if args.kind == "literals" else f"p4 + {index}"
            if args.kind == "nested":
                value = f"abs({value})"
            values.append(value)
        expression = ", ".join(values)
        source = args.source.read_bytes() if args.source else "\n".join(
            f"instr {number + 1}\niCount = lenarray(fillarray({expression}))\nendin"
            for number in range(args.instruments)).encode()
        samples = []
        iterations = args.warmups + args.repeats
        calls_per_engine = (iterations + 1,) if args.reuse_engine else repeat(1, iterations)
        for calls in calls_per_engine:
            csound = lib.csoundCreate(None, b"")
            if not csound:
                raise RuntimeError("csoundCreate failed")
            lib.csoundCreateMessageBuffer(csound, 0)
            try:
                if lib.csoundSetOption(csound, b"-n -d -m0") != 0:
                    raise RuntimeError("csoundSetOption failed")
                if args.passes is not None:
                    for option in optimizer_options(args.passes):
                        if lib.csoundSetOption(csound, option.encode()):
                            raise RuntimeError("optimizer option failed")
                    controls = lib.csoundQueryGlobalVariable(csound, b"__orc_optimizer")
                    if not controls or controls[0] != args.passes:
                        raise RuntimeError("optimizer option was not applied")
                if not args.reuse_engine and lib.csoundCompileOrc(
                    csound, b"sr=48000\nksmps=64\nnchnls=1\n0dbfs=1", 0
                ):
                    raise RuntimeError("engine setup failed")
                for _ in range(calls):
                    if args.phase == "parse":
                        start = time.perf_counter_ns()
                        tree = lib.csoundParseOrc(csound, source)
                        elapsed = time.perf_counter_ns() - start
                        ok = bool(tree)
                        if tree:
                            lib.csoundDeleteTree(csound, tree)
                    else:
                        start = time.perf_counter_ns()
                        status = lib.csoundCompileOrc(csound, source, 0)
                        elapsed = time.perf_counter_ns() - start
                        ok = status == 0
                    if not ok:
                        raise RuntimeError(lib.csoundGetFirstMessage(csound))
                    samples.append(elapsed / 1e6)
            finally:
                lib.csoundDestroyMessageBuffer(csound)
                lib.csoundDestroy(csound)
        warm_samples = samples[-args.repeats:]
        result = {"arguments": count, "median_ms": statistics.median(warm_samples),
                  "samples_ms": warm_samples}
        if args.reuse_engine:
            result["cold_ms"] = samples[0]
        results.append(result)
    print(json.dumps({"library": str(args.library.resolve()), "phase": args.phase,
                      "source": str(args.source) if args.source else None,
                      "kind": args.kind if not args.source else None,
                      "instruments": args.instruments if not args.source else None,
                      "repeats": args.repeats, "warmups": args.warmups,
                      "passes": args.passes, "platform": platform.platform(),
                      "library_sha256": hashlib.sha256(args.library.read_bytes()).hexdigest(),
                      "results": results}, indent=2))


if __name__ == "__main__":
    main()
