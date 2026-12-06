<CsTest>
description = "swtamp operator overloads k*:swt and swt*:k apply linear gain"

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

instr 1
  aInput = 0.25
  wIn:swt swtanal aInput, 32, 32, 1, 2, 4, 0, 0, 1
  kIn:k[] swtget wIn, -1
  wOut1:swt = 0.5 * wIn
  wOut2:swt = wIn * 0.5
  kOut1:k[] swtget wOut1, -1
  kOut2:k[] swtget wOut2, -1
  kCycle init 0
  kCycle += 1
  if kCycle >= 2 && kCycle <= 8 then
    kIndex = 0
    while kIndex < lenarray(kIn) do
      if abs(kOut1[kIndex] - (kIn[kIndex] * 0.5)) > 0.00001 then
        printks "swtamp mul k*swt failed at %d\n", 0, kIndex
        exitnowk(-1)
      endif
      if abs(kOut2[kIndex] - (kIn[kIndex] * 0.5)) > 0.00001 then
        printks "swtamp mul swt*k failed at %d\n", 0, kIndex
        exitnowk(-1)
      endif
      kIndex += 1
    od
    gkChecks += 1
  endif
endin

instr 9
  if i(gkChecks) != 7 then
    prints "swtamp mul checks incomplete: %d\n", i(gkChecks)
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
