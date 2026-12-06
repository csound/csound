<CsTest>
description = "swtmix blends two SWT streams with optional balance and supports + overload"
[expect]
exit = 0
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d 
</CsOptions>
<CsInstruments>
sr = 44100
ksmps = 32
nchnls = 1
0dbfs = 1

instr 1
  a1 = 0.25
  a2 = 0.75
  w1:swt swtanal a1, 32, 32, 1, 2, 4, 0, 0, 1
  w2:swt swtanal a2, 32, 32, 1, 2, 4, 0, 0, 1
  kIn1:k[] swtget w1, -1
  kIn2:k[] swtget w2, -1

  kbal = 0.25
  wm:swt swtmix w1, w2, kbal
  kM:k[] swtget wm, -1

  wa:swt = w1 + w2
  kA:k[] swtget wa, -1

  kCycle init 0
  kCycle += 1
  if kCycle == 2 then
    kI = 0
    while kI < 96 do
      kWantM = 0.75 * kIn1[kI] + 0.25 * kIn2[kI]
      kWantA = 0.5 * (kIn1[kI] + kIn2[kI])
      if abs(kM[kI] - kWantM) > 0.0001 then
        printks "swtmix balance failed at %d got=%g want=%g\n", 0, kI, kM[kI], kWantM
        exitnowk(-1)
      endif
      if abs(kA[kI] - kWantA) > 0.0001 then
        printks "swtmix + overload failed at %d got=%g want=%g\n", 0, kI, kA[kI], kWantA
        exitnowk(-1)
      endif
      kI += 1
    od
  endif
endin

instr 2
  a1 = 0.25
  a2 = 0.75
  w1:swt swtanal a1, 32, 32, 1, 2, 4, 0, 0, 1
  w2:swt swtanal a2, 32, 32, 1, 2, 4, 0, 0, 1
  kIn1:k[] swtget w1, -1
  kIn2:k[] swtget w2, -1

  kbal = 0.25
  wm:swt swtmix  w1, w2
  kM:k[] swtget wm, -1

  wa:swt = w1 + w2
  kA:k[] swtget wa, -1

  kCycle init 0
  kCycle += 1
  if kCycle == 2 then
    kI = 0
    while kI < 96 do
      kWantM = 0.5 * kIn1[kI] + 0.5 * kIn2[kI]
      kWantA = 0.5 * (kIn1[kI] + kIn2[kI])
      if abs(kM[kI] - kWantM) > 0.0001 then
        printks "swtmix balance failed at %d got=%g want=%g\n", 0, kI, kM[kI], kWantM
        exitnowk(-1)
      endif
      if abs(kA[kI] - kWantA) > 0.0001 then
        printks "swtmix + overload failed at %d got=%g want=%g\n", 0, kI, kA[kI], kWantA
        exitnowk(-1)
      endif
      kI += 1
    od
  endif
endin

</CsInstruments>
<CsScore>
i 1 0 0.01
i 2 0 0.01
e
</CsScore>
</CsoundSynthesizer>
