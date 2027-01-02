<CsTest>
description = "parallel k-rate returning schedule() forces pending-output hash table growth without racing capacity reads"

[expect]
exit = 0
output = ["pass parallel schedule"]
output_excludes = ["FAIL"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0 -j4
</CsOptions>
<CsInstruments>
sr=48000
ksmps=64
nchnls=1
0dbfs=1

instr 1
  kDelay init 1
  child:Instr = schedule(2, kDelay, .01)
endin

instr 2
endin

instr 10
  prints "pass parallel schedule\n"
endin
</CsInstruments>
<CsScore>
i1 0 .1
i1 0 .1
i1 0 .1
i1 0 .1
i1 0 .1
i1 0 .1
i1 0 .1
i1 0 .1
i1 0 .1
i1 0 .1
i1 0 .1
i1 0 .1
i1 0 .1
i1 0 .1
i1 0 .1
i1 0 .1
i10 .3 0
e
</CsScore>
</CsoundSynthesizer>
