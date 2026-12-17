<CsTest>
description = "swtvoc modulator-only restart keeps downstream consumers in sync"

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
gkPostEnergyChecks init 0

instr 1
  aCar = 0.5
  gwCar@global:swt swtanal aCar, 32, 32, 1, 2, 4, 0, 0, 1
endin

instr 2
  aMod = p4
  gwMod@global:swt swtanal aMod, 32, 32, 1, 2, 4, 0, 0, 1
endin

instr 3
  gwOut@global:swt swtvoc gwCar, gwMod, 0, 1, 0, 1, 0
  aOut swtsynth gwOut
  kEnergy = rms(aOut)
  if timeinsts() > 0.17 && kEnergy > 0.000001 then
    gkPostEnergyChecks += 1
  endif
endin

instr 9
  if i(gkPostEnergyChecks) == 0 then
    prints "swtvoc produced no downstream signal after modulator restart\n"
    exitnow(-1)
  endif
endin
</CsInstruments>
<CsScore>
i 1 0 0.3
i 2 0 0.1 0
i 3 0 0.3
i 2 0.1 0.2 0.5
i 9 0.31 0.01
e
</CsScore>
</CsoundSynthesizer>
