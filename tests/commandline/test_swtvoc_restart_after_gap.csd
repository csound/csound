<CsTest>
description = "swtvoc modulator restart after an output gap keeps downstream consumers in sync"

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
gkPostEnergyChecks init 0

instr 1
  aCar = 0.5
  gwCar@global:swt swtanal aCar, 32, 32, 1, 2, 4, 0, 0, 1
endin

instr 2
  if timeinsts() < 0.02 || timeinsts() >= 0.05 then
    aMod = p4
    gwMod@global:swt swtanal aMod, 32, 32, 1, 2, 4, 0, 0, 1
  endif
endin

instr 3
  gwOut@global:swt swtvoc gwCar, gwMod, 0, 1, 0, 1, 0
  aOut swtsynth gwOut
  kEnergy = rms(aOut)
  if timeinsts() > 0.15 && kEnergy > 0.000001 then
    gkPostEnergyChecks += 1
  endif
endin

instr 9
  if i(gkPostEnergyChecks) == 0 then
    prints "swtvoc produced no downstream signal after a restart following an output gap\n"
    exitnow(-1)
  endif
endin
</CsInstruments>
<CsScore>
i 1 0 0.2
i 2 0 0.07 0.25
i 2 0.10 0.10 0.5
i 3 0 0.2
i 9 0.21 0.01
e
</CsScore>
</CsoundSynthesizer>
