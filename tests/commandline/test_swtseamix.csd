<CsTest>
description = "swtseamix winner-takes-all modes produce finite output and select stronger band"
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

instr 1
  a1 = 0.1
  a2 = 0.9
  w1:swt swtanal a1, 32, 32, 1, 2, 4, 0, 0, 1
  w2:swt swtanal a2, 32, 32, 1, 2, 4, 0, 0, 1
  kIn1:k[] swtget w1, -1
  kIn2:k[] swtget w2, -1

  wBias:swt swtseamix w1, w2, 0, 0
  kBias:k[] swtget wBias, -1
  wHyst:swt swtseamix w1, w2, 1, 0
  kHyst:k[] swtget wHyst, -1
  wMetric:swt swtseamix w1, w2, 2, 1
  kMetric:k[] swtget wMetric, -1

  kCycle init 0
  kCycle += 1
  if kCycle == 3 then
    kI = 0
    while kI < 96 do
      if kBias[kI] != kBias[kI] || kHyst[kI] != kHyst[kI] || kMetric[kI] != kMetric[kI] then
        printks "swtseamix NaN at %d\n", 0, kI
        exitnowk(-1)
      endif
      /* stronger stream is w2 (0.9) in all bands */
      if abs(kBias[kI] - kIn2[kI]) > 0.05 then
        printks "swtseamix bias did not select stronger band at %d got=%g want=%g\n", 0, kI, kBias[kI], kIn2[kI]
        exitnowk(-1)
      endif
      if abs(kHyst[kI] - kIn2[kI]) > 0.05 then
        printks "swtseamix hyst did not select stronger band at %d got=%g want=%g\n", 0, kI, kHyst[kI], kIn2[kI]
        exitnowk(-1)
      endif
      if abs(kMetric[kI] - kIn2[kI]) > 0.05 then
        printks "swtseamix metric did not select stronger band at %d got=%g want=%g\n", 0, kI, kMetric[kI], kIn2[kI]
        exitnowk(-1)
      endif
      kI += 1
    od
  endif
endin
</CsInstruments>
<CsScore>
i 1 0 0.02
e
</CsScore>
</CsoundSynthesizer>
