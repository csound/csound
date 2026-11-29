<CsTest>
description = "swtaddsyn resynthesises SWT subbands, applies k-rate controls, and stays silent for silent frames"
[expect]
exit = 0
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0 --sample-accurate
</CsOptions>
<CsInstruments>
sr = 44100
ksmps = 32
nchnls = 1
0dbfs = 1
gkSilentBad init 0
gkSilentChecks init 0
gkActive[] init 4
gkBad[] init 4
gkChecks[] init 4
gkCross[] init 4
gkPrev[] init 4

instr 1
  aIn = 0
  w:swt swtanal aIn, 64, 64, 1, 4, 2, 0, 0, 1
  aOut swtaddsyn w, 1, 1, 0, 0, 1
  kCycle init 0
  kCycle += 1
  if kCycle >= 12 && kCycle <= 24 then
    kIndex = 0
    while kIndex < ksmps do
      kValue vaget kIndex, aOut
      if abs(kValue) > 1e-6 then
        gkSilentBad += 1
      endif
      kIndex += 1
    od
    gkSilentChecks += 1
  endif
endin

instr 2
  aIn oscili 0.2, 997
  w:swt swtanal aIn, 64, 64, 1, 4, 2, 0, 0, 1
  aOut swtaddsyn w, p4, p5, p6, 0, 1
  kCycle init 0
  kCycle += 1
  if kCycle >= 20 && kCycle <= 40 then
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
  if gkSilentChecks != 13 || gkSilentBad != 0 then
    printks "swtaddsyn silent-frame check failed: cycles=%d bad=%d\n", 0, gkSilentChecks, gkSilentBad
    exitnowk(-1)
  endif
  kCrossMin[] init 4
  kCrossMax[] init 4
  kCrossMin[0] = 21
  kCrossMax[0] = 25
  kCrossMin[1] = 44
  kCrossMax[1] = 48
  kCrossMin[2] = 39
  kCrossMax[2] = 43
  kCrossMin[3] = 31
  kCrossMax[3] = 35
  kVariant = 0
  while kVariant < 4 do
    if gkChecks[kVariant] != 21 || gkActive[kVariant] < 100 || gkBad[kVariant] != 0 || gkCross[kVariant] < kCrossMin[kVariant] || gkCross[kVariant] > kCrossMax[kVariant] then
      printks "swtaddsyn resynthesis check %d failed: cycles=%d active=%d bad=%d crosses=%d expected=%d..%d\n", 0, kVariant, gkChecks[kVariant], gkActive[kVariant], gkBad[kVariant], gkCross[kVariant], kCrossMin[kVariant], kCrossMax[kVariant]
      exitnowk(-1)
    endif
    kVariant += 1
  od
endin
</CsInstruments>
<CsScore>
i 1 0 0.2
i 2 0 0.25 1 1 0 0
i 2 0.3 0.25 2 1 0 1
i 2 0.6 0.25 1 1 1000 2
i 2 0.9 0.25 1 1 500 3
i 9 1.2 0.05
e
</CsScore>
</CsoundSynthesizer>
