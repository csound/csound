<CsTest>
description = "swtamp mode 5 rejects invalid function table"

[expect]
exit = "nonzero"
stderr = ["swtamp: invalid function table for mode 5"]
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
  aInput = 0.2
  wIn:swt swtanal aInput, 32, 32, 1, 2, 4, 0, 0, 1
  wOut:swt swtamp wIn, 1.0, 5, 1.0, 99
  aOut swtsynth wOut
  out aOut
endin
</CsInstruments>
<CsScore>
i 1 0 0.01
e
</CsScore>
</CsoundSynthesizer>
