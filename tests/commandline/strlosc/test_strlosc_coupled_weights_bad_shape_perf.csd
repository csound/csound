<CsTest>
description = "strlosc array variant stops when W, empty at init, is filled with a shape that is not N x N"

[expect]
exit = "nonzero"
stderr = ["PERF ERROR in instr 1 (opcode strlosc)", "[strlosc] array of weights must be 2-D of size NxN"]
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

; W is empty when strlosc runs its init pass, so init accepts it;
; it is then filled 2 x 3 and must be refused at perf
instr 1
    amp:k[] = fillarray(1, 1)
    freq:k[] = fillarray(440, 441)
    lam:k[] = fillarray(10, 10)
    beta:k[] = fillarray(0, 0)
    a0:i[] = fillarray(1, 1)
    ph:i[] = fillarray(0, 0)
    W:k[][] init 0
    re:a[], im:a[] = strlosc(amp, freq, lam, beta, W, 1, a0, ph)
    src:k[][] init 2, 3
    W = src
endin
</CsInstruments>
<CsScore>
i1 0 0.1
</CsScore>
</CsoundSynthesizer>
