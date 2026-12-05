<CsTest>
description = "swtvoc keeps finite gain and power across the binary32 range"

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
  aSilence = 0
  wIn:swt swtanal aSilence, 32, 32, 1, 2, 1, 0, 0, 1
  kCar:k[] init 64
  kMod:k[] init 64
  kCycle init 0
  kCycle += 1
  kDepth = 0.5
  if p5 == 0 then
    ; Carrier and modulator powers have a 1:4 ratio even if the window
    ; spans frames on either side of the scaling threshold.
    kCarValue = (kCycle % 2 == 0 ? 1e30 : 0.01)
    kModValue = 2 * kCarValue
    kExpected = 1.5
  elseif p5 == 1 then
    ; The unweighted quotient exceeds the maximum finite float.
    kCarValue = 1e-6
    kModValue = 1e38
    kExpected = 16
  elseif p5 == 2 then
    ; A normal binary32 depth gives a finite gain even on hosts that
    ; flush subnormals to zero. The unweighted quotient still overflows.
    kCarValue = 2 ^ (-2)
    kModValue = 2 ^ 126
    kDepth = 2 ^ (-125)
    kExpected = 9
  else
    kCarValue = 1
    kModValue = 0.25
    kExpected = 0.5 + 0.5 * sqrt(30/32) * kModValue
  endif
  kIndex = 0
  while kIndex < 64 do
    kCar[kIndex] = kCarValue
    kMod[kIndex] = kModValue
    kIndex += 1
  od
  if p5 == 3 then
    ; Nonfinite coefficients count as silence when measuring power.
    kNegative init -1
    kLarge init 1000
    kMod[0] = sqrt(kNegative)
    kMod[1] = exp(kLarge)
  endif
  wCar:swt swtset wIn, kCar, -1
  wMod:swt swtset wIn, kMod, -1
  wOut:swt swtvoc wCar, wMod, 1, kDepth, p4, 3, 0
  kOut:k[] swtget wOut, -1
  if kCycle >= 3 && kCycle <= 8 then
    kGain = kOut[0] / kCarValue
    if !(abs(kGain - kExpected) < 1e-5) then
      printks "swtvoc range failed: window=%d cycle=%d gain=%g expected=%g\n", 0, p4, kCycle, kGain, kExpected
      exitnowk(-1)
    endif
    gkChecks += 1
  endif
endin

instr 9
  if i(gkChecks) != 60 then
    prints "swtvoc range checks did not complete: %d\n", i(gkChecks)
    exitnow(-1)
  endif
endin
</CsInstruments>
<CsScore>
i 1 0 0.015 0 0
i 1 0.02 0.015 1 0
i 1 0.04 0.015 2 0
i 1 0.06 0.015 0 1
i 1 0.08 0.015 1 1
i 1 0.10 0.015 2 1
i 1 0.12 0.015 0 2
i 1 0.14 0.015 1 2
i 1 0.16 0.015 2 2
i 1 0.18 0.015 0 3
i 9 0.20 0.01
e
</CsScore>
</CsoundSynthesizer>
