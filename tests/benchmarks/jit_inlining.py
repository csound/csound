#!/usr/bin/env python3
"""Time UDOs that call small UDOs, with and without --enable-jit-udo-inline.

    python3 jit_inlining.py CSOUND [--notes 1 8] [--runs 5]

Each piece of code is there twice: with calls to a small UDO, and with the same
arithmetic written out in place of each call, which is what inlining can reach.
Figures are ns of CPU time per voice-sample: the fastest run, less the fastest
without the piece. Before that, the output must be equal in all modes.
"""
import argparse
import sys

from jit_filters import KSMPS, SR, audio, csd, run

STAGES = 10

# One pole of a low-pass, with its state in the UDO.
POLE = """
opcode Pole, k, kk
 kin, kc xin
 kz init 0
 kz = kz + kc*(kin - kz)
 xout kz
endop
"""
POLE_BY_REFERENCE = """
opcode Pole(kin:k, kc:k):k
 kz init 0
 kz = kz + kc*(kin - kz)
 kout = kz
 xout kout
endop
"""
POLE_CALL = "  ks Pole ks, kc\n"
POLE_LINE = "  kz%d = kz%d + kc*(ks - kz%d)\n  ks = kz%d\n"

# A second-order section, as in an equaliser with many bands.
SECTION = """
opcode Section, k, kkk
 kin, kc, kg xin
 kw1 init 0
 kw2 init 0
 ka = 2 - 2*kc
 kb = (1 - kc)*(1 - kc)
 kw = kin + ka*kw1 - kb*kw2
 kout = kin + kg*(kw - kw2)
 kw2 = kw1
 kw1 = kw
 xout kout
endop
"""
SECTION_CALL = "  ks Section ks, kc, 0.1\n"
SECTION_LINE = """  ka%d = 2 - 2*kc
  kb%d = (1 - kc)*(1 - kc)
  kw = ks + ka%d*kv%d - kb%d*ku%d
  ks = ks + 0.1*(kw - ku%d)
  ku%d = kv%d
  kv%d = kw
"""

# x where x + x^3 is the input, by Newton's method: a UDO with a loop.
SOLVE = """
opcode Solve, k, k
 kin xin
 kx = kin
 kn = 0
 while kn < 4 do
  kx = kx - (kx + kx*kx*kx - kin)/(1 + 3*kx*kx)
  kn += 1
 od
 xout kx
endop
"""
SOLVE_CALL = "  ks Solve ks\n"
SOLVE_LINE = """  kx = ks
  kn2 = 0
  while kn2 < 4 do
   kx = kx - (kx + kx*kx*kx - ks)/(1 + 3*kx*kx)
   kn2 += 1
  od
  ks = kx
"""

# Whole blocks of audio.
MIX = """
opcode Mix, a, aak
 a1, a2, kmix xin
 aout = a1*(1 - kmix) + a2*kmix
 xout aout
endop
"""
MIX_CALL = " as Mix as, ain, 0.25\n"
MIX_LINE = " as = as*(1 - 0.25) + ain*0.25\n"


def numbered(line, count):
    return "".join(line.replace("%d", str(i)) for i in range(count))


def states(names, count):
    return "".join(f" {name}{i} init 0\n" for name in names
                   for i in range(count))


def loop(inits, body):
    """A UDO that goes over the samples of the block."""
    return f"""
opcode Test, a, ak
 ain, kc xin
 aout init 0
{inits} kn = 0
 while kn < ksmps do
  ks = ain[kn]
{body}  aout[kn] = ks
  kn += 1
 od
 xout aout
endop
"""


def sample(inits, body):
    """The same with setksmps 1, which notes can run together."""
    return f"""
opcode Test, a, ak
 ain, kc xin
 setksmps 1
{inits} ks downsamp ain
{body} xout a(ks)
endop
"""


def block(body):
    return f"""
opcode Test, a, ak
 ain, kc xin
 as = ain
{body} xout as
endop
"""


CALL = "a2 Test a1, 0.3"
POLE_STATES = states(["kz"], STAGES)
SECTION_STATES = states(["ku", "kv"], STAGES)
PIECES = {  # name: (with calls, written out)
    "10 poles": (POLE + loop("", POLE_CALL * STAGES),
                 loop(POLE_STATES, numbered(POLE_LINE, STAGES))),
    "10 poles, new style": (
        POLE_BY_REFERENCE + loop("", POLE_CALL * STAGES),
        loop(POLE_STATES, numbered(POLE_LINE, STAGES))),
    "10 poles, setksmps 1": (POLE + sample("", POLE_CALL * STAGES),
                             sample(POLE_STATES, numbered(POLE_LINE, STAGES))),
    "10 sections": (SECTION + loop("", SECTION_CALL * STAGES),
                    loop(SECTION_STATES, numbered(SECTION_LINE, STAGES))),
    "1 solver": (SOLVE + loop("", SOLVE_CALL), loop("", SOLVE_LINE)),
    "10 mixes of blocks": (MIX + block(MIX_CALL * STAGES),
                           block(MIX_LINE * STAGES)),
}


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("csound")
    parser.add_argument("--notes", type=int, nargs="+", default=[1, 8])
    parser.add_argument("--runs", type=int, default=5)
    parser.add_argument("--seconds", type=int, default=40)
    args = parser.parse_args()
    jit = ["--enable-jit"]
    inline = ["--enable-jit", "--enable-jit-udo-inline"]
    modes = [("interpreter", 0, []), ("JIT", 0, jit), ("JIT inline", 0, inline),
             ("by hand, JIT", 1, jit)]

    for name, texts in PIECES.items():
        reference = audio(args.csound, csd(texts[0], CALL, 3, 1, KSMPS), [])
        if max(map(abs, reference)) == 0:
            sys.exit(f"{name} is silent, which proves nothing")
        for mode, which, options in modes:
            text = csd(texts[which], CALL, 3, 1, KSMPS)
            if audio(args.csound, text, options) != reference:
                sys.exit(f"{name}: {mode} gives other output")

    best = {}
    pieces = {"nothing": ("", "")} | PIECES
    for _ in range(args.runs):
        for notes in args.notes:
            for name, texts in pieces.items():
                call = CALL if name != "nothing" else ""
                for mode, which, options in modes:
                    text = csd(texts[which], call, notes,
                               args.seconds // notes, KSMPS)
                    time = run(args.csound, text, ["-n", *options])
                    key = notes, name, mode
                    best[key] = min(best.get(key, time), time)
    for notes in args.notes:
        samples = args.seconds // notes * notes * SR
        print(f"\n{notes} note{'s' if notes > 1 else ''}")
        print(" " * 24 + "".join(f"{mode:>14}" for mode, _, _ in modes))
        for name in PIECES:
            print(f"{name:<24}" + "".join(
                f"{(best[notes, name, mode] - best[notes, 'nothing', mode]) * 1e9 / samples:14.1f}"
                for mode, _, _ in modes))


if __name__ == "__main__":
    main()
