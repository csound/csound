<CsTest>
description = "swtamp mode 5 with table number change"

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
giShape1 ftgen 1, 0, 1025, 7, -1, 1024, 1
giShape2 ftgen 2, 0, 1025, 7, -1, 1024, 1

instr 1
  aInput = 0.2
  wIn:swt swtanal aInput, 32, 32, 1, 2, 4, 0, 0, 1
  kIn:k[] swtget wIn, -1

  kCycle init 0
  kCycle += 1

  if kCycle == 1 then
    ifn = 1
  elseif kCycle == 50 then
    ifn = 2
  endif

  wOut:swt swtamp wIn, 1.0, 5, 1.0, ifn
  kOut:k[] swtget wOut, -1

  if kCycle >= 2 && kCycle <= 49 then
    kIndex = 0
    while kIndex < lenarray(kIn) do
      if abs(kOut[kIndex] - kIn[kIndex]) > 0.02 then
        printks "swtamp table 1 lookup failed: idx=%d got=%g expected~%g\n", 0, kIndex, kOut[kIndex], kIn[kIndex]
        exitnowk(-1)
      endif
      kIndex += 1
    od
    gkChecks += 1
  elseif kCycle >= 50 && kCycle <= 98 then
    kIndex = 0
    while kIndex < lenarray(kIn) do
      if abs(kOut[kIndex] - kIn[kIndex]) > 0.02 then
        printks "swtamp table 2 lookup failed: idx=%d got=%g expected~%g\n", 0, kIndex, kOut[kIndex], kIn[kIndex]
        exitnowk(-1)
      endif
      kIndex += 1
    od
    gkChecks += 1
  endif
endin

instr 9
  if i(gkChecks) != 97 then
    prints "swtamp table checks incomplete: %d\n", i(gkChecks)
    exitnow(-1)
  endif
endin
</CsInstruments>
<CsScore>
i 1 0 3.0
i 9 3.01 0.01
e
</CsScore>
</CsoundSynthesizer>
