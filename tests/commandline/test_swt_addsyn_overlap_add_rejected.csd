<CsTest>
description = "swtaddsyn rejects overlap-add SWT frames at init"

[expect]
exit = "nonzero"
stderr = ["swtaddsyn: overlap-add SWT frames not supported"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0 --sample-accurate
</CsOptions>
<CsInstruments>
sr = 44100
ksmps = 32
nchnls = 1
0dbfs = 1

instr 1
  aInput = 0.25
  addWave@global:swt swtanal aInput, 64, 16, 1, 4, 2, 0, 1, 2
endin

instr 2
  aOutput swtaddsyn addWave, 1, 1, 0, 0, 1
endin
</CsInstruments>
<CsScore>
i 1 0 0.05
i 2 0 0.1
e
</CsScore>
</CsoundSynthesizer>
