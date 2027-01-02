<CsTest>
description = "pausing and resuming a manually performed native instance keeps its open file and continues state"

[expect]
exit = 0
output = ["pass native pause file"]
output_excludes = ["FAIL", "write failure"]
output_regex = ["voice cycle=1", "voice cycle=2", "voice cycle=3", "voice cycle=4",
                "voice cycle=5", "voice cycle=6", "voice cycle=7", "voice cycle=8"]
stderr_excludes = ["write failure in dumpk", "PERF ERROR"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr=1000
ksmps=10
nchnls=1
0dbfs=1

instr Voice
  kCycle init 0
  kCycle += 1
  printks "voice cycle=%g\n", 0, kCycle
  dumpk kCycle, "native_pause_file.dat", 7, 0
endin

instr 1
  voice:Instr = create(Voice)
  iErr = init(voice)
  kCycle timeinstk
  if kCycle == 2 then
    pause voice, 1
  endif
  if kCycle == 4 then
    pause voice, 0
  endif
  kErr = perf(voice)
endin

instr 10
  prints "pass native pause file\n"
endin
</CsInstruments>
<CsScore>
i1 0 0.1
i10 0.15 0
e
</CsScore>
</CsoundSynthesizer>
