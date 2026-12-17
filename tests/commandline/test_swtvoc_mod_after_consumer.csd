<CsTest>
description = "swtvoc preserves a carrier pulse when the modulator runs after it"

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
gkPulseSeen init 0

instr 1
  kCycle init 0
  kCycle += 1
  kAmp = 0.25
  if kCycle == 20 then
    kAmp = 0.5
  endif
  aCar = kAmp
  gwCar@global:swt swtanal aCar, 32, 32, 1, 2, 4, 0, 0, 1
endin

instr 3
  aMod = 0.25
  gwMod@global:swt swtanal aMod, 32, 32, 1, 2, 4, 0, 0, 1
endin

instr 2
  gwOut@global:swt swtvoc gwCar, gwMod, 1, 0, 0, 1, 0
  kOut:k[] swtget gwOut, -1
  if abs(kOut[0]) > 0.4 then
    gkPulseSeen += 1
  endif
endin

instr 9
  if i(gkPulseSeen) == 0 then
    prints "swtvoc lost the carrier pulse when the modulator ran last\n"
    exitnow(-1)
  endif
endin
</CsInstruments>
<CsScore>
i 1 0 0.2
i 2 0.02 0.18
i 3 0.019 0.181
i 9 0.21 0.01
e
</CsScore>
</CsoundSynthesizer>
