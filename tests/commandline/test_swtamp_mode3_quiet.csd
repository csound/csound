<CsTest>
description = "swtamp mode 3 preserves quiet driven input without cancellation"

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
  ; Drive and gain cancel (1e-18 * 1e18 ~ 1), so mode 3 should reduce to
  ; x * (1 - tanh(0.3)^2) instead of cancelling to zero.
  wOut:swt swtamp wIn, 1e18, 3, 1e-18
  kOut:k[] swtget wOut, -1
  kb = tanh(0.3)
  kScale = 1 - kb * kb
  kCycle init 0
  kCycle += 1
  if kCycle >= 2 && kCycle <= 8 then
    kIndex = 0
    while kIndex < lenarray(kIn) do
      kExpected = kIn[kIndex] * kScale
      if abs(kOut[kIndex] - kExpected) > 0.001 + 0.001 * abs(kExpected) then
        printks "swtamp mode3 quiet failed: idx=%d got=%g expected=%g\n", 0, kIndex, kOut[kIndex], kExpected
        exitnowk(-1)
      endif
      if abs(kExpected) > 0.0001 then
        gkNonZero += 1
      endif
      kIndex += 1
    od
    gkChecks += 1
  endif
endin

instr 9
  if i(gkChecks) != 7 || i(gkNonZero) < 1 then
    prints "swtamp mode3 quiet checks incomplete: %d %d\n", i(gkChecks), i(gkNonZero)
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
