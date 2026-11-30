<CsTest>
description = "swtvoc rejects an in-place output stream"

[expect]
exit = "nonzero"
stderr = ["swtvoc: in-place processing is not supported"]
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
  wMod:swt swtanal aMod, 32, 32, 1, 2, 4, 0, 0, 1
  wCar swtvoc wCar, wMod, 0, 1, 0, 1, 0
endin
</CsInstruments>
<CsScore>
i 1 0 0.02
e
</CsScore>
</CsoundSynthesizer>
