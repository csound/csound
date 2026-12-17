<CsTest>
description = "swtfilter a-rate frames are published before their delayed synthesis interval"

[expect]
exit = 0
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 44100
ksmps = 8
nchnls = 1
0dbfs = 1
gkBeforeChecks init 0
gkOnsetChecks init 0

instr 1
  aInput = 0.25
  wIn:swt swtanal aInput, 32, 32, 0, 1, 1, 0, 0, 1
  aMode = 2
  aBand = 0
  aSlope = 16
  wFiltered:swt swtfilter wIn, aMode, aBand, aSlope
  aOut swtsynth wFiltered
  kCycle init 0
  kCycle += 1
  if kCycle == 8 then
    kLastBefore vaget 7, aOut
    if abs(kLastBefore) > 0.000001 then
      printks "swtfilter a-rate output started too early: %g\n", 0, kLastBefore
      exitnowk(-1)
    endif
    gkBeforeChecks += 1
  endif
  if kCycle == 9 then
    kOnset vaget 0, aOut
    if abs(kOnset) < 0.0005 then
      printks "swtfilter a-rate output missed its delayed onset: %g\n", 0, kOnset
      exitnowk(-1)
    endif
    gkOnsetChecks += 1
  endif
endin

instr 9
  if i(gkBeforeChecks) != 1 || i(gkOnsetChecks) != 1 then
    prints "swtfilter a-rate latency checks did not complete: %d %d\n", i(gkBeforeChecks), i(gkOnsetChecks)
    exitnow(-1)
  endif
endin
</CsInstruments>
<CsScore>
i 1 0 0.01
i 9 0.02 0.01
e
</CsScore>
</CsoundSynthesizer>
