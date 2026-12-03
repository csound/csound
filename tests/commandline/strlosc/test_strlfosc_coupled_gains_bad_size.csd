<CsTest>
description = "strlfosc array variant rejects a gain matrix that is not N x M"

[expect]
exit = "nonzero"
stderr = ["[strlosc] gains must be a 2-D array of size N x M (oscillators x forces)"]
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

; N = 2 oscillators, M = 1 source, but G is 2 x 2
instr 1
    amp:k[] = fillarray(1, 1)
    freq:k[] = fillarray(440, 441)
    lam:k[] = fillarray(50, 50)
    beta:k[] = fillarray(0, 0)
    W:k[][] init 2, 2
    a0:i[] = fillarray(1, 1)
    ph:i[] = fillarray(0, 0)
    F:a[] init 1
    F[0] = poscil(1, 441)
    G:k[][] init 2, 2
    re:a[], im:a[] = strlfosc(amp, freq, lam, beta, W, 0, F, G, a0, ph)
endin
</CsInstruments>
<CsScore>
i1 0 0.1
</CsScore>
</CsoundSynthesizer>
