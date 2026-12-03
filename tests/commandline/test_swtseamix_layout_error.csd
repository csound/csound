<CsTest>
description = "swtseamix rejects mismatched SWT layouts"
[expect]
exit = 1
stderr = ["swtseamix: input SWT layouts must match"]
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
  a1 = 0.1
  a2 = 0.2
  w1:swt swtanal a1, 32, 32, 1, 2, 4, 0, 0, 1
  w2:swt swtanal a2, 32, 32, 2, 2, 4, 0, 0, 1
  wm:swt swtseamix w1, w2, 0, 0
endin
</CsInstruments>
<CsScore>
i 1 0 0.01
e
</CsScore>
</CsoundSynthesizer>
