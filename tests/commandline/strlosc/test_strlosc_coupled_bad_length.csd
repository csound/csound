<CsTest>
description = "strlosc array variant rejects parameter arrays whose length is not N"

[expect]
exit = "nonzero"
stderr = ["[strlosc] amp, freq, lambda and beta must be 1-D arrays of length N"]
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

; N = 3 from W, but freq has only 2 elements
instr 1
    amp:k[] = fillarray(1, 1, 1)
    freq:k[] = fillarray(440, 441)
    lam:k[] = fillarray(10, 10, 10)
    beta:k[] = fillarray(0, 0, 0)
    W:k[][] init 3, 3
    a0:i[] = fillarray(1, 1, 1)
    ph:i[] = fillarray(0, 0, 0)
    re:a[], im:a[] = strlosc(amp, freq, lam, beta, W, 1, a0, ph)
endin
</CsInstruments>
<CsScore>
i1 0 0.1
</CsScore>
</CsoundSynthesizer>
