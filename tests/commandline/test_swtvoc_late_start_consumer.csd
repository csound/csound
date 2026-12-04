<CsTest>
description = "swtvoc late-start output restarts cleanly for swtsynth"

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
gkSynthEnergyChecks init 0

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
endin

instr 4
  aSynth swtsynth gwOut
  kEnergy = rms(aSynth)
  if timeinsts() > 0.05 && kEnergy > 0.000001 then
    gkSynthEnergyChecks += 1
  endif
endin

instr 9
  if i(gkSynthEnergyChecks) == 0 then
    prints "swtvoc late-start output produced no downstream signal\n"
    exitnow(-1)
  endif
endin
</CsInstruments>
<CsScore>
i 1 0 0.2
i 2 0.02 0.18
i 3 0.02 0.18
i 4 0.02 0.18
i 9 0.21 0.01
e
</CsScore>
</CsoundSynthesizer>
