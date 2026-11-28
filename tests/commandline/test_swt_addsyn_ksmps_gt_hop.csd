<CsTest>
description = "swtaddsyn consumes every SWT frame in order when ksmps exceeds the hop size"
[expect]
exit = 0
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0 --sample-accurate
</CsOptions>
<CsInstruments>
sr = 44100
ksmps = 128
nchnls = 1
0dbfs = 1
gkActive[] init 4
gkBad[] init 4
gkChecks[] init 4
gkCross[] init 4
gkPrev[] init 4

instr 1
  aIn oscili 0.2, 997
  w:swt swtanal aIn, 64, 64, 1, 4, 2, 0, 0, 1
  aOut swtaddsyn w, p4, p5, p6, 0, 1
  kCycle init 0
  kCycle += 1
  if kCycle >= 10 && kCycle <= 20 then
    kIndex = 0
    while kIndex < ksmps do
      kValue vaget kIndex, aOut
      if abs(kValue) > 0.001 then
        gkActive[p7] += 1
      endif
      if abs(kValue) > 10 then
        gkBad[p7] += 1
      endif
      if kValue > 0 && gkPrev[p7] <= 0 then
        gkCross[p7] += 1
      endif
      gkPrev[p7] = kValue
      kIndex += 1
    od
    gkChecks[p7] += 1
  endif
endin

instr 9
  kCrossMin[] init 4
  kCrossMax[] init 4
  kCrossMin[0] = 49
  kCrossMax[0] = 55
  kCrossMin[1] = 94
  kCrossMax[1] = 104
  kCrossMin[2] = 74
  kCrossMax[2] = 82
  kCrossMin[3] = 61
  kCrossMax[3] = 69
  kVariant = 0
  while kVariant < 4 do
    if gkChecks[kVariant] != 11 || gkActive[kVariant] < 100 || gkBad[kVariant] != 0 || gkCross[kVariant] < kCrossMin[kVariant] || gkCross[kVariant] > kCrossMax[kVariant] then
      printks "swtaddsyn ksmps>hop check %d failed: cycles=%d active=%d bad=%d crosses=%d expected=%d..%d\n", 0, kVariant, gkChecks[kVariant], gkActive[kVariant], gkBad[kVariant], gkCross[kVariant], kCrossMin[kVariant], kCrossMax[kVariant]
      exitnowk(-1)
    endif
    kVariant += 1
  od
endin
</CsInstruments>
<CsScore>
i 1 0 0.25 1 1 0 0
i 1 0.3 0.25 2 1 0 1
i 1 0.6 0.25 1 1 1000 2
i 1 0.9 0.25 1 1 500 3
i 9 1.2 0.05
e
</CsScore>
</CsoundSynthesizer>
