#!/usr/bin/env python3
"""Time filters written as UDOs with and without --enable-jit.

    python3 jit_filters.py CSOUND [CSOUND ...] [--notes 1 8] [--runs 5]

Each UDO is a port of an opcode in C, which is timed too. There are two ports:
one with setksmps 1, and one with a loop over the samples of the block, which
keeps out of it what only changes with the block. Figures are ns of CPU
time per voice-sample for the filter alone: the fastest run, less the fastest
without the filter. The interpreter is the one of the first program. Before
that, compiled and interpreted output must be equal, and the largest difference
from the opcode is shown.
"""
import argparse
import array
import os
import re
import subprocess
import sys
import tempfile

SR = 48000
KSMPS = 64

# The low-pass of zdf2pole. tan() is only needed when the cutoff changes.
ZDF = """
opcode Zdf2pole, a, akk
 ain, kcf, kq xin
 setksmps 1
 kz1 init 0
 kz2 init 0
 klast init -1
 kg init 0
 if kcf != klast then
  klast = kcf
  kg = (2*sr)*tan(2*$M_PI*kcf*(0.5/sr))*(0.5/sr)
 endif
 kR = 1/(2*kq)
 kin downsamp ain
 khp = (kin - (2*kR + kg)*kz1 - kz2) / (1 + (2*kR*kg) + kg*kg)
 kbp = kg*khp + kz1
 klp = kg*kbp + kz2
 kz1 = kg*khp + kbp
 kz2 = kg*kbp + klp
 aout = klp
 xout aout
endop
"""

# mvclpf1, a Moog ladder, with a cutoff at audio rate. That takes log2(), floor()
# and a power of two for every sample. The opcode also adds 1e-6 to the first
# stage once in each block, which %s is for.
MVC = """
opcode Mvclpf1, a, aak
 ain, acf, kres xin
 setksmps 1
 kc1 init 0
 kc2 init 0
 kc3 init 0
 kc4 init 0
 kc5 init 0
 kin downsamp ain
 kcf downsamp acf
 kratio = kcf / 261.62556416
 if kratio <= 0 then
  kw = 0
 elseif kcf >= sr then
  kw = 2
 else
  kt = log2(kratio) + 10.82
  kwhole = floor(kt)
  kt = kt - kwhole
  kw = 2^kwhole * (1 + kt*(0.6930 + kt*(0.2416 + kt*(0.0517 + kt*0.0137)))) / sr
 endif
 if kw < 0.8 then
  kw = kw * (1 - 0.4*kw - 0.125*kw*kw)
 else
  kw = kw * 0.6
  if kw > 0.92 then
   kw = 0.92
  endif
 endif
 %s
 kx = kin - 4.2*kres*kc5 + 1e-10
 kc1 = kc1 + kw*(kx - kc1/(1 + abs(kc1)))
 kx = kc1/(1 + abs(kc1))
 kc2 = kc2 + kw*(kx - kc2)
 kc3 = kc3 + kw*(kc2 - kc3)
 kc4 = kc4 + kw*(kc3 - kc4)
 aout = kc4
 kc5 = kc5 + 0.5*(kc4 - kc5)
 xout aout
endop
"""

# biquad, whose coefficients come divided by a0, which the opcode does itself.
BIQUAD = """
opcode Biquad, a, akkkkk
 ain, kb0, kb1, kb2, ka1, ka2 xin
 setksmps 1
 kx1 init 0
 kx2 init 0
 ky1 init 0
 ky2 init 0
 kin downsamp ain
 kout = kb0*kin + kb1*kx1 + kb2*kx2 - ka1*ky1 - ka2*ky2
 kx2 = kx1
 kx1 = kin
 ky2 = ky1
 ky1 = kout
 xout a(kout)
endop
"""

LOOP = " kn = 0\n while kn < ksmps do\n%s  kn += 1\n od\n xout aout\nendop\n"

ZDF_LOOP = """
opcode Zdf2poleLoop, a, akk
 ain, kcf, kq xin
 aout init 0
 kz1 init 0
 kz2 init 0
 kg = (2*sr)*tan(2*$M_PI*kcf*(0.5/sr))*(0.5/sr)
 kR = 1/(2*kq)
 kd = 1 + (2*kR*kg) + kg*kg
""" + LOOP % """  khp = (ain[kn] - (2*kR + kg)*kz1 - kz2) / kd
  kbp = kg*khp + kz1
  klp = kg*kbp + kz2
  kz1 = kg*khp + kbp
  kz2 = kg*kbp + klp
  aout[kn] = klp
"""

MVC_LOOP = """
opcode Mvclpf1Loop, a, aak
 ain, acf, kres xin
 aout init 0
 kc1 init 0
 kc2 init 0
 kc3 init 0
 kc4 init 0
 kc5 init 0
 kc1 += 1e-6
""" + LOOP % """  kcf = acf[kn]
  kratio = kcf / 261.62556416
  if kratio <= 0 then
   kw = 0
  elseif kcf >= sr then
   kw = 2
  else
   kt = log2(kratio) + 10.82
   kwhole = floor(kt)
   kt = kt - kwhole
   kw = 2^kwhole * (1 + kt*(0.6930 + kt*(0.2416 + kt*(0.0517 + kt*0.0137)))) / sr
  endif
  if kw < 0.8 then
   kw = kw * (1 - 0.4*kw - 0.125*kw*kw)
  else
   kw = kw * 0.6
   if kw > 0.92 then
    kw = 0.92
   endif
  endif
  kx = ain[kn] - 4.2*kres*kc5 + 1e-10
  kc1 = kc1 + kw*(kx - kc1/(1 + abs(kc1)))
  kx = kc1/(1 + abs(kc1))
  kc2 = kc2 + kw*(kx - kc2)
  kc3 = kc3 + kw*(kc2 - kc3)
  kc4 = kc4 + kw*(kc3 - kc4)
  aout[kn] = kc4
  kc5 = kc5 + 0.5*(kc4 - kc5)
"""

BIQUAD_LOOP = """
opcode BiquadLoop, a, akkkkk
 ain, kb0, kb1, kb2, ka1, ka2 xin
 aout init 0
 kx1 init 0
 kx2 init 0
 ky1 init 0
 ky2 init 0
""" + LOOP % """  kin = ain[kn]
  kout = kb0*kin + kb1*kx1 + kb2*kx2 - ka1*ky1 - ka2*ky2
  kx2 = kx1
  kx1 = kin
  ky2 = ky1
  ky1 = kout
  aout[kn] = kout
"""

# comb, a delay line with feedback, kept in an array. The loop is as a user wrote it.
DELAY = """
opcode Delay(aIn:a, kFb:k, iTime:i):a
 setksmps 1
 kDel[] init int(sr*iTime)
 ilen = lenarray(kDel)
 kp init 0
 kin downsamp aIn
 kout = kDel[kp]
 kDel[kp] = kin + kout*kFb
 kp = kp + 1
 if kp >= ilen then
  kp = 0
 endif
 xout(a(kout))
endop
"""

DELAY_LOOP = """
opcode MyDelay(aIn:a, kFb:k, iTime:i):a
  kDel[] init int(sr*iTime)
  ilen = lenarray(kDel)
  kp init 0
  aOut init 0
  kn = 0
  while kn < ksmps do
    aOut[kn] = kDel[kp]
    kDel[kp] = aIn[kn] + aOut[kn]*kFb
    kp = kp + 1
    if kp >= ilen then
      kp = 0
    endif
    kn = kn + 1
  od
  xout(aOut)
endop
"""

# name: (the opcode's line, that of the UDO, the UDO, the UDO to compare with the
# opcode, that of the UDO with a loop, that UDO)
FILTERS = {
    "zdf2pole": ("a2 zdf2pole a1, kcf, 4",
                 "a2 Zdf2pole a1, kcf, 4", ZDF, ZDF,
                 "a2 Zdf2poleLoop a1, kcf, 4", ZDF_LOOP),
    "mvclpf1": ("a2 mvclpf1 a1, acf, 0.5",
                "a2 Mvclpf1 a1, acf, 0.5", MVC % "", MVC % "kc1 = kc1 + 1e-6",
                "a2 Mvclpf1Loop a1, acf, 0.5", MVC_LOOP),
    "biquad": ("a2 biquad a1, kb0, kb1, kb0, 1, ka1, ka2",
               "a2 Biquad a1, kb0, kb1, kb0, ka1, ka2", BIQUAD, BIQUAD,
               "a2 BiquadLoop a1, kb0, kb1, kb0, ka1, ka2", BIQUAD_LOOP),
    # a feedback of 0.5, which comb takes as a reverberation time
    "comb": ("a2 comb a1, -6.9078*0.1/log(0.5), 0.1",
             "a2 Delay a1, 0.5, 0.1", DELAY, DELAY,
             "a2 MyDelay a1, 0.5, 0.1", DELAY_LOOP),
}


def csd(udo, call, notes, seconds, ksmps):
    score = "".join(f"i1 0 {seconds} {1 + i * .13}\n" for i in range(notes))
    return f"""<CsoundSynthesizer>
<CsInstruments>
sr={SR}
ksmps={ksmps}
nchnls=1
0dbfs=1
{udo}
instr 1
 a1 oscili 0.05, 110*p4
 klfo oscili 1, 0.3*p4
 alfo oscili 1, 3*p4
 kcf = 1500 + 1000*klfo
 acf = 1500 + 1000*alfo
 kw = 2*$M_PI*kcf/sr
 kal = sin(kw)/8
 kb1 = (1 - cos(kw))/(1 + kal)
 kb0 = kb1/2
 ka1 = -2*cos(kw)/(1 + kal)
 ka2 = (1 - kal)/(1 + kal)
 a2 = a1
 {call}
 out a2
endin
</CsInstruments>
<CsScore>
{score}e
</CsScore>
</CsoundSynthesizer>
"""


def cpu_time(command, env):
    """Run a program. Returns its exit code, output and seconds of CPU time."""
    pipes = {"stdout": subprocess.PIPE, "stderr": subprocess.STDOUT}
    if os.name == "nt":
        import ctypes
        with subprocess.Popen(command, env=env, **pipes) as process:
            output = process.communicate()[0]
            times = [ctypes.c_uint64() for _ in range(4)]
            ctypes.windll.kernel32.GetProcessTimes(
                ctypes.c_void_p(int(process._handle)), *map(ctypes.byref, times))
            return process.returncode, output, times[3].value * 1e-7
    import resource
    before = resource.getrusage(resource.RUSAGE_CHILDREN).ru_utime
    done = subprocess.run(command, env=env, **pipes)
    after = resource.getrusage(resource.RUSAGE_CHILDREN).ru_utime
    return done.returncode, done.stdout, after - before


def run(program, text, options):
    """Seconds of CPU time."""
    with tempfile.TemporaryDirectory() as folder:
        path = os.path.join(folder, "filter.csd")
        with open(path, "w") as f:
            f.write(text)
        env = dict(os.environ, OPCODE7DIR64=os.path.dirname(program))
        code, output, seconds = cpu_time([program, "-d", *options, path], env)
        if code != 0:
            sys.exit(output.decode(errors="replace"))
        return seconds


def audio(program, text, jit):
    with tempfile.TemporaryDirectory() as folder:
        path = os.path.join(folder, "out.raw")
        run(program, text, ["-h", "--format=double", "-o", path] + jit)
        samples = array.array("d")
        with open(path, "rb") as f:
            samples.frombytes(f.read())
        return samples


JIT = ["--enable-jit"]


def require(program, text, options, message):
    """Stop unless this message shows that the options do something. Csound only
    warns about those it was built without, and then interprets. It also does that
    if there is no executable memory, which it finds after the message."""
    with tempfile.TemporaryDirectory() as folder:
        path = os.path.join(folder, "test.csd")
        with open(path, "w") as f:
            f.write(text)
        env = dict(os.environ, OPCODE7DIR64=os.path.dirname(program))
        code, output, _ = cpu_time(
            [program, "-d", "-n", "--verbose=0x200", *options, path], env)
    output = output.decode(errors="replace")
    if code != 0:
        sys.exit(output)
    if (not re.search(message, output)
            or re.search("JIT .*: executable memory is not available", output)):
        sys.exit(f"{program} compiles nothing with {' '.join(options)}. Is it built "
                 "with USE_JIT, and can it get executable memory?")


def check(programs, name):
    opcode, call, udo, exact, loop_call, loop = FILTERS[name]
    for program in programs:
        require(program, csd(udo, call, 1, 1, KSMPS), JIT,
                r"JIT (?!instr)\w+ compiled for sample loop")
        require(program, csd(loop, loop_call, 1, 1, KSMPS), JIT,
                r"JIT (?!instr)\w+ compiled for any block")
    # The opcode's work for each block is the same with blocks of one sample.
    for style, line, text, port, ksmps in (
            ("setksmps 1", call, udo, exact, 1),
            ("a loop", loop_call, loop, loop, KSMPS)):
        orchestra = csd(text, line, 8, 2, KSMPS)
        interpreted = audio(programs[0], orchestra, [])
        for program in programs:
            if audio(program, orchestra, JIT) != interpreted:
                sys.exit(f"{name}: compiled output differs with {program}")
        a = audio(programs[0], csd(port, line, 1, 1, ksmps), JIT)
        c = audio(programs[0], csd("", opcode, 1, 1, ksmps), [])
        worst = max(abs(x - y) for x, y in zip(a, c))
        print(f"{name} with {style}: compiled and interpreted are equal, and at "
              f"most {worst:.1g} from the opcode, with a peak of "
              f"{max(map(abs, c)):.2g}")


def measure(programs, notes, seconds, runs):
    first = programs[0]
    modes = [(first, [])] + [(program, JIT) for program in programs]
    lines = {"none": ("", "")}
    for name, (opcode, call, udo, _, loop_call, loop) in FILTERS.items():
        lines[name + " in C"] = ("", opcode)
        lines[name + " setksmps 1"] = (udo, call)
        lines[name + " loop"] = (loop, loop_call)
    # turns, so that a busy machine slows all of them
    best = {}
    for _ in range(runs):
        for line, (udo, call) in lines.items():
            text = csd(udo, call, notes, seconds, KSMPS)
            for mode, (program, jit) in enumerate(modes):
                taken = run(program, text, ["-n", *jit])
                key = line, mode
                best[key] = min(best.get(key, taken), taken)
    scale = 1e9 / (seconds * SR * notes)
    for line in list(lines)[1:]:
        figures = [(best[line, mode] - best["none", mode]) * scale
                   for mode in range(len(modes))]
        print(f"{notes:5d}  {line:20s}" + "".join(f"{x:13.1f}" for x in figures),
              flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("programs", nargs="+", metavar="CSOUND")
    parser.add_argument("--notes", type=int, nargs="+", default=[1, 8])
    parser.add_argument("--runs", type=int, default=5)
    parser.add_argument("--seconds", type=int, default=160,
                        help="length of the score for one note")
    args = parser.parse_args()
    programs = [os.path.abspath(program) for program in args.programs]
    for name in FILTERS:
        check(programs, name)
    print("notes  filter                interpreter"
          + "".join(f"        jit {i + 1}" for i in range(len(programs))))
    for notes in args.notes:
        measure(programs, notes, max(args.seconds // notes, 1), args.runs)


if __name__ == "__main__":
    main()
