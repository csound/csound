<CsTest>
description = "swtvoc reports mismatched carrier and modulator layouts"

[expect]
exit = "nonzero"
stderr = ["swtvoc: carrier/modulator SWT layout mismatch"]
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

instr 1
  aCar = 0.5
  aMod = 0.25
  wCar:swt swtanal aCar, 32, 32, 1, 2, 4, 0, 0, 1
  wMod:swt swtanal aMod, 64, 64, 1, 2, 4, 0, 0, 1
  wOut:swt swtvoc wCar, wMod, 0, 1, 0, 1, 0
endin
</CsInstruments>
<CsScore>
i 1 0 0.02
e
</CsScore>
</CsoundSynthesizer>
