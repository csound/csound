<CsTest>
description = "strlosc array variant rejects a non-square weight matrix"

[expect]
exit = "nonzero"
stderr = ["[strlosc] array of weights must be 2-D of size NxN with N > 0"]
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
    amp:k[] = fillarray(1, 1)
    freq:k[] = fillarray(440, 441)
    lam:k[] = fillarray(10, 10)
    beta:k[] = fillarray(0, 0)
    W:k[][] init 2, 3
    a0:i[] = fillarray(1, 1)
    ph:i[] = fillarray(0, 0)
    re:a[], im:a[] = strlosc(amp, freq, lam, beta, W, 1, a0, ph)
endin
</CsInstruments>
<CsScore>
i1 0 0.1
</CsScore>
</CsoundSynthesizer>
