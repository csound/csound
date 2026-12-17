<CsTest>
description = "strlosc array variant rejects an empty amp0, which sets N"

[expect]
exit = "nonzero"
stderr = ["[strlosc] initial amps must be a 1-D array of N > 0 elements"]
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

; N is taken from amp0, an i-array: it cannot be filled later
instr 1
    amp:k[] = fillarray(1, 1)
    freq:k[] = fillarray(440, 441)
    lam:k[] = fillarray(10, 10)
    beta:k[] = fillarray(0, 0)
    W:k[][] init 2, 2
    a0:i[] init 0
    ph:i[] = fillarray(0, 0)
    re:a[], im:a[] = strlosc(amp, freq, lam, beta, W, 1, a0, ph)
endin
</CsInstruments>
<CsScore>
i1 0 0.1
</CsScore>
</CsoundSynthesizer>
