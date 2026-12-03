<CsTest>
description = "strlosc array variant stops when a parameter array is shortened during performance"

[expect]
exit = "nonzero"
stderr = ["[strlosc] amp, freq, lambda and beta must keep length N"]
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

; freq is shortened at k-rate: reading it as N = 2 would go out of bounds
instr 1
    amp:k[] = fillarray(0.7, 0.5)
    freq:k[] = fillarray(440, 330)
    lam:k[] = fillarray(10, 10)
    beta:k[] = fillarray(0, 0)
    W:k[][] init 2, 2
    a0:i[] = fillarray(0.2, 0.2)
    ph:i[] = fillarray(0, 0)
    if timeinsts() > 0.1 then
        trim(freq, 1)
    endif
    re:a[], im:a[] = strlosc(amp, freq, lam, beta, W, 0, a0, ph)
endin
</CsInstruments>
<CsScore>
i1 0 0.3
</CsScore>
</CsoundSynthesizer>
