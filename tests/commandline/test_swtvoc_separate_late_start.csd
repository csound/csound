<CsTest>
description = "swtvoc handles a modulator from a separate instrument starting after the carrier"

[expect]
exit = 0
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 32000
ksmps = 32
nchnls = 1
0dbfs = 1
gkSawOutput init 0

instr 1
  aCar = 0.5
  gwCar@global:swt swtanal aCar, 32, 32, 1, 2, 4, 0, 0, 1
endin

instr 2
  aMod = 0.25
  gwMod@global:swt swtanal aMod, 32, 32, 1, 2, 4, 0, 0, 1
endin

instr 3
  gwOut@global:swt swtvoc gwCar, gwMod, 0, 1, 0, 1, 0
  kOut:k[] swtget gwOut, -1
  kCycle init 0
  kCycle += 1
  if kCycle >= 3 && kCycle <= 16 then
    kEnergy = 0
    kIndex = 0
    while kIndex < 64 do
      kEnergy += abs(kOut[kIndex])
      if kOut[kIndex] != kOut[kIndex] then
        printks "swtvoc separate late start produced a non-finite value: %g\n", 0, kOut[kIndex]
        exitnowk(-1)
      endif
      kIndex += 1
    od
    if kEnergy > 0.000001 then
      gkSawOutput += 1
    endif
  endif
endin

instr 9
  if i(gkSawOutput) == 0 then
    prints "swtvoc separate late start never produced output\n"
    exitnow(-1)
  endif
endin
</CsInstruments>
<CsScore>
i 1 0 0.2
i 2 0.02 0.18
i 3 0.02 0.18
i 9 0.21 0.01
e
</CsScore>
</CsoundSynthesizer>
