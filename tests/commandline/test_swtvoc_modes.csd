<CsTest>
description = "swtvoc k-rate modes apply bounded subband gains"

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
  aCar = 0.5
  aMod = 0.25
  wCar:swt swtanal aCar, 32, 32, 1, 2, 4, 0, 0, 1
  wMod:swt swtanal aMod, 32, 32, 1, 2, 4, 0, 0, 1
  kMode init p4
  kDepth init p5
  wOut:swt swtvoc wCar, wMod, kMode, kDepth, 0, 1, 0
  kCar:k[] swtget wCar, -1
  kMod:k[] swtget wMod, -1
  kOut:k[] swtget wOut, -1
  kCycle init 0
  kCycle += 1
  if kCycle >= 3 && kCycle <= 8 then
    kBand = 0
    while kBand < 2 do
      kModSq = 0
      kCarSq = 0
      kIndex = 0
      while kIndex < 32 do
        kPos = kBand * 32 + kIndex
        kModSq += kMod[kPos] * kMod[kPos]
        kCarSq += kCar[kPos] * kCar[kPos]
        kIndex += 1
      od
      kModRms = sqrt(kModSq / 32 + 0.000000000001)
      kCarRms = sqrt(kCarSq / 32 + 0.000000000001)
      if kMode == 1 then
        kRatio = kModRms / (kCarRms + 0.000000000001)
        kGain = 1 + kDepth * (kRatio - 1)
      else
        kGain = kModRms
      endif
      if kGain < 0 then
        kGain = 0
      elseif kGain > 16 then
        kGain = 16
      endif
      kIndex = 0
      while kIndex < 32 do
        kPos = kBand * 32 + kIndex
        kWanted = kCar[kPos] * kGain
        if abs(kOut[kPos] - kWanted) > 0.00001 then
          printks "swtvoc mode failed: cycle=%d mode=%d pos=%d got=%g expected=%g\n", 0, kCycle, kMode, kPos, kOut[kPos], kWanted
          exitnowk(-1)
        endif
        kIndex += 1
      od
      kBand += 1
    od
    gkChecks += 1
  endif
endin

instr 9
  if i(gkChecks) != 36 then
    prints "swtvoc mode checks did not complete: %d\n", i(gkChecks)
    exitnow(-1)
  endif
endin
</CsInstruments>
<CsScore>
i 1 0 0.02 0 0
i 1 0.03 0.02 0 1
i 1 0.06 0.02 1 0
i 1 0.09 0.02 1 0.5
i 1 0.12 0.02 1 1
i 1 0.15 0.02 99 1
i 9 0.18 0.01
e
</CsScore>
</CsoundSynthesizer>
