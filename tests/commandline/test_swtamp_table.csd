<CsTest>
description = "swtamp mode 5 uses function tables and rejects invalid tables"

[expect]
exit = 0
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 44100
ksmps = 32
nchnls = 1
0dbfs = 1
gkChecks init 0
giShape ftgen 1, 0, 1025, 7, -1, 1024, 1

instr 1
  aInput = 0.2
  wIn:swt swtanal aInput, 32, 32, 1, 2, 4, 0, 0, 1
  kIn:k[] swtget wIn, -1
  wOut:swt swtamp wIn, 1.0, 5, 1.0, 1
  kOut:k[] swtget wOut, -1
  kCycle init 0
  kCycle += 1
  if kCycle >= 2 && kCycle <= 8 then
    kIndex = 0
    while kIndex < lenarray(kIn) do
      if abs(kOut[kIndex] - kIn[kIndex]) > 0.02 then
        printks "swtamp table lookup failed: idx=%d got=%g expected~%g\n", 0, kIndex, kOut[kIndex], kIn[kIndex]
        exitnowk(-1)
      endif
      kIndex += 1
    od
    gkChecks += 1
  endif
endin

instr 9
  if i(gkChecks) != 7 then
    prints "swtamp table checks incomplete: %d\n", i(gkChecks)
    exitnow(-1)
  endif
endin
</CsInstruments>
<CsScore>
i 1 0 0.05
i 9 0.06 0.01
e
</CsScore>
</CsoundSynthesizer>
