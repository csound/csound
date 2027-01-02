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

from jit_filters import KSMPS, SR, audio, csd, require, run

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

# UDOs that call an opcode: one per block, and one with some audio arithmetic.
SMOOTH = """
opcode Smooth, k, kk
 kin, kamt xin
 ks portk kin, 0.01
 xout ks*kamt + kin*0.1
endop
"""
SMOOTH_CALL = " kc Smooth kc, 0.9\n"
SMOOTH_LINE = " kp%d portk kc, 0.01\n kc = kp%d*0.9 + kc*0.1\n"
TONE = """
opcode Soft, a, ak
 ain, kcf xin
 af tone ain, kcf
 xout af*0.8 + ain*0.1
endop
"""
TONE_CALL = " as Soft as, 2000\n"
TONE_LINE = " af%d tone as, 2000\n as = af%d*0.8 + as*0.1\n"

# A comb filter for one sample, with its delay line in an array.
COMB = """
opcode Comb, k, kk
 kin, kfb xin
 kLine[] init 301
 kat init 0
 kout = kin + kLine[kat]*kfb
 kLine[kat] = kout
 kat = (kat + 1 < 301 ? kat + 1 : 0)
 xout kout*0.5
endop
"""
COMB_CALL = "  ks Comb ks, 0.5\n"
COMB_LINE = """  ko = ks + kLine%d[kat%d]*0.5
  kLine%d[kat%d] = ko
  kat%d = (kat%d + 1 < 301 ? kat%d + 1 : 0)
  ks = ko*0.5
"""

# Filters that go over the block themselves, with an opcode call between them.
LOWPASS = """
opcode Low, a, ak
 ain, kc xin
 aout init 0
 kz1 init 0
 kz2 init 0
 kz3 init 0
 kn = 0
 while kn < ksmps do
  kz1 = kz1 + kc*(ain[kn] - kz1)
  kz2 = kz2 + kc*(kz1 - kz2)
  kz3 = kz3 + kc*(kz2 - kz3)
  aout[kn] = kz3
  kn += 1
 od
 xout aout
endop
"""
LOWPASS_CALL = " as Low as, kc\n as tone as, 9000\n"
LOWPASS_LINE = """ kn = 0
 while kn < ksmps do
  kx%d = kx%d + kc*(as[kn] - kx%d)
  ky%d = ky%d + kc*(kx%d - ky%d)
  kz%d = kz%d + kc*(ky%d - kz%d)
  as[kn] = kz%d
  kn += 1
 od
 as tone as, 9000
"""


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


def block(body, inits=""):
    return f"""
opcode Test, a, ak
 ain, kc xin
{inits} as = ain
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
    "10 smoothers (portk)": (
        SMOOTH + block(SMOOTH_CALL * STAGES + " as = as*kc\n"),
        block(numbered(SMOOTH_LINE, STAGES) + " as = as*kc\n")),
    "10 soft tones (tone)": (TONE + block(TONE_CALL * STAGES),
                             block(numbered(TONE_LINE, STAGES))),
    "4 combs in arrays": (
        COMB + loop("", COMB_CALL * 4),
        loop("".join(f" kLine{i}[] init 301\n kat{i} init 0\n"
                     for i in range(4)), numbered(COMB_LINE, 4))),
    "4 loops next to tone": (
        LOWPASS + block(LOWPASS_CALL * 4),
        block(numbered(LOWPASS_LINE, 4), states(["kx", "ky", "kz"], 4))),
}


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("csound")
    parser.add_argument("--notes", type=int, nargs="+", default=[1, 8])
    parser.add_argument("--runs", type=int, default=5)
    parser.add_argument("--seconds", type=int, default=40)
    parser.add_argument("--only", nargs="+", metavar="WORD",
                        help="just the pieces with one of these in the name")
    args = parser.parse_args()
    if args.only:
        for name in list(PIECES):
            if not any(word in name for word in args.only):
                del PIECES[name]
    jit = ["--enable-jit"]
    inline = ["--enable-jit", "--enable-jit-udo-inline"]
    modes = [("interpreter", 0, []), ("JIT", 0, jit), ("JIT inline", 0, inline),
             ("by hand, JIT", 1, jit)]

    for name, texts in PIECES.items():
        require(args.csound, csd(texts[0], CALL, 1, 1, KSMPS), inline,
                r"JIT .* inlined [1-9]\d* UDO calls")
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
            seconds = max(args.seconds // notes, 1)
            for name, texts in pieces.items():
                call = CALL if name != "nothing" else ""
                for mode, which, options in modes:
                    text = csd(texts[which], call, notes, seconds, KSMPS)
                    time = run(args.csound, text, ["-n", *options])
                    key = notes, name, mode
                    best[key] = min(best.get(key, time), time)
    for notes in args.notes:
        samples = max(args.seconds // notes, 1) * notes * SR
        print(f"\n{notes} note{'s' if notes > 1 else ''}")
        print(" " * 24 + "".join(f"{mode:>14}" for mode, _, _ in modes))
        for name in PIECES:
            print(f"{name:<24}" + "".join(
                f"{(best[notes, name, mode] - best[notes, 'nothing', mode]) * 1e9 / samples:14.1f}"
                for mode, _, _ in modes))


if __name__ == "__main__":
    main()
