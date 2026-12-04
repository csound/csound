<CsTest>
description = "i-rate scale2 rejects a zero-width input range at initialization"

[expect]
exit = "nonzero"
stderr_regex = ['INIT ERROR[^\n]*scale2: input maximum must exceed minimum']
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 1024
ksmps = 1
nchnls = 1
0dbfs = 1

instr 1
  iOut scale2 .5, 0, 1, 1, 1
endin
</CsInstruments>
<CsScore>
i 1 0 .01
</CsScore>
</CsoundSynthesizer>
