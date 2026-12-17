<CsTest>
description = "swtamp applies linear gain and nonlinear modes to SWT streams"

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
gkNonZero init 0

instr 1
  aInput = 0.2
  wIn:swt swtanal aInput, 32, 32, 1, 2, 4, 0, 0, 1
  kIn:k[] swtget wIn, -1
  wOut:swt swtamp wIn, 0.5, 0
  kOut:k[] swtget wOut, -1
  kCycle init 0
  kCycle += 1
  if kCycle >= 2 && kCycle <= 8 then
    kIndex = 0
    while kIndex < lenarray(kIn) do
      if abs(kOut[kIndex] - (kIn[kIndex] * 0.5)) > 0.00001 then
        printks "swtamp linear failed: idx=%d got=%g expected=%g\n", 0, kIndex, kOut[kIndex], kIn[kIndex] * 0.5
        exitnowk(-1)
      endif
      kIndex += 1
    od
    gkChecks += 1
  endif
endin

instr 2
  aInput = 0.9
  wIn:swt swtanal aInput, 32, 32, 1, 2, 4, 0, 0, 1
  w1:swt swtamp wIn, 1.0, 1, 2.0
  w2:swt swtamp wIn, 1.0, 2, 2.0
  w3:swt swtamp wIn, 1.0, 3, 2.0
  w4:swt swtamp wIn, 1.0, 4, 2.0
  k1:k[] swtget w1, -1
  k2:k[] swtget w2, -1
  k3:k[] swtget w3, -1
  k4:k[] swtget w4, -1
  kCycle init 0
  kCycle += 1
  if kCycle >= 2 && kCycle <= 8 then
    kIndex = 0
    while kIndex < lenarray(k1) do
      if abs(k1[kIndex]) > 1.00001 || abs(k2[kIndex]) > 0.6668 || abs(k4[kIndex]) > 1.00001 then
        printks "swtamp bounds failed: i=%d %g %g %g\n", 0, kIndex, k1[kIndex], k2[kIndex], k4[kIndex]
        exitnowk(-1)
      endif
      if k3[kIndex] != k3[kIndex] then
        printks "swtamp mode3 nan at %d\n", 0, kIndex
        exitnowk(-1)
      endif
      if abs(k1[kIndex]) > 0.000001 then
        gkNonZero += 1
      endif
      kIndex += 1
    od
    gkChecks += 1
  endif
endin

instr 9
  if i(gkChecks) != 14 || i(gkNonZero) < 1 then
    prints "swtamp checks incomplete: %d %d\n", i(gkChecks), i(gkNonZero)
    exitnow(-1)
  endif
endin
</CsInstruments>
<CsScore>
i 1 0 0.05
i 2 0.06 0.05
i 9 0.12 0.01
e
</CsScore>
</CsoundSynthesizer>
