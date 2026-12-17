<CsTest>
description = "strlosc rejects a negative initial amplitude"

[expect]
exit = "nonzero"
stderr = ["[strlosc] initial amplitude must be >= 0"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 48000
ksmps  = 32
nchnls = 1
0dbfs  = 1

instr 1
    re:a, im:a = strlosc(1, 440, 10, 0, -0.5, 0)
endin
</CsInstruments>
<CsScore>
i1 0 0.1
</CsScore>
</CsoundSynthesizer>
