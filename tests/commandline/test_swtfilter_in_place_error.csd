<CsTest>
description = "swtfilter rejects an in-place output stream"

[expect]
exit = "nonzero"
stderr = ["swtfilter: in-place filtering is not supported"]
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
  aInput = 0.25
  wave:swt swtanal aInput, 32, 32, 1, 2, 4, 0, 0, 1
  wave swtfilter wave, 0, 0, 1
endin
</CsInstruments>
<CsScore>
i 1 0 0.02
e
</CsScore>
</CsoundSynthesizer>
