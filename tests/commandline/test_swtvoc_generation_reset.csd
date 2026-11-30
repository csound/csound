<CsTest>
description = "swtvoc resets internal state when a modulator stream restarts"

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
  aMod = p4
  gwCar@global:swt swtanal aCar, 32, 32, 1, 2, 4, 0, 0, 1
  gwMod@global:swt swtanal aMod, 32, 32, 1, 2, 4, 0, 0, 1
endin

instr 2
  gwOut@global:swt swtvoc gwCar, gwMod, 1, 1, 0, 1, 0
  aOut swtsynth gwOut
  kOut:k[] swtget gwOut, -1
  kCycle init 0
  kCycle += 1
  if kCycle > 12 then
    kIndex = 0
    while kIndex < 64 do
      if kOut[kIndex] != kOut[kIndex] || abs(kOut[kIndex]) > 1000000 then
        printks "swtvoc generation reset produced a non-finite value: %g\n", 0, kOut[kIndex]
        exitnowk(-1)
      endif
      kIndex += 1
    od
    gkChecks += 1
  endif
endin

instr 9
  if i(gkChecks) == 0 then
    prints "swtvoc generation reset checks did not complete\n"
    exitnow(-1)
  endif
endin
</CsInstruments>
<CsScore>
i 1 0 0.1 0.25
i 2 0 0.22
i 1 0.1 0.1 0.5
i 9 0.23 0.01
e
</CsScore>
</CsoundSynthesizer>
