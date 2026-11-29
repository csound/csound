<CsTest>
description = "swtaddsyn starts a mid-block note at the sample-accurate onset"

[expect]
exit = 0
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0 --sample-accurate
</CsOptions>
<CsInstruments>
sr = 32000
ksmps = 32
nchnls = 1
0dbfs = 1
gkEarlyChecks init 0
gkOnsetChecks init 0

instr 1
  aInput = 0.5
  sourceWave@global:swt swtanal aInput, 64, 64, 1, 2, 4, 0, 0, 1
endin

instr 2
  aOutput swtaddsyn sourceWave, 1, 1, 0, 0, 1
  kCycle init 0
  kCycle += 1
  if kCycle == 2 then
    kIndex = 16
    while kIndex < ksmps do
      kValue vaget kIndex, aOutput
      if abs(kValue) > 0.000001 then
        printks "swtaddsyn mid-block start played early: sample=%d value=%g\n", 0, 48 + kIndex, kValue
        exitnowk(-1)
      endif
      kIndex += 1
    od
    gkEarlyChecks += 1
  endif
  if kCycle == 3 then
    kOnset vaget 0, aOutput
    if abs(kOnset) < 0.01 then
      printks "swtaddsyn mid-block start missed onset: sample=%d value=%g\n", 0, 64, kOnset
      exitnowk(-1)
    endif
    gkOnsetChecks += 1
  endif
endin

instr 3
  if i(gkEarlyChecks) != 1 || i(gkOnsetChecks) != 1 then
    prints "swtaddsyn mid-block start checks did not complete: %d %d\n", i(gkEarlyChecks), i(gkOnsetChecks)
    exitnow(-1)
  endif
endin
</CsInstruments>
<CsScore>
i 1 0 0.03
i 2 0.0005 0.02
i 3 0.021 0.01
e
</CsScore>
</CsoundSynthesizer>
