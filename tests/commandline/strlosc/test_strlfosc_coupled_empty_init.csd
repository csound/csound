<CsTest>
description = "strlfosc array variant: G may be empty at init; an empty G means no forcing"
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n
</CsOptions>
<CsInstruments>
sr = 48000
ksmps  = 32
nchnls = 1
0dbfs  = 1

; ============================================================
; G (and W) declared empty (init 0). Filled by an assignment
; placed after the opcode, they are empty at init and filled at
; perf; never filled, they stay empty for the whole note.
; ============================================================

; phase advance between two complex samples
opcode dphase(re0:k, im0:k, re1:k, im1:k):k
    xout(taninv2(im1 * re0 - re1 * im0, re1 * re0 + im1 * im0))
endop

; mean frequency of oscillator 0 over [1, 2] s, Kahan-compensated
opcode meanfreq(re:a, im:a):k
    x:k = downsamp(re)
    y:k = downsamp(im)
    px:k init 1
    py:k init 0
    acc:k init 0
    comp:k init 0
    t:k = timeinsts()
    if t > 1 && t <= 2 then
        dy:k = dphase(px, py, x, y) - comp
        sum:k = acc + dy
        comp = (sum - acc) - dy
        acc = sum
    endif
    px = x
    py = y
    xout(acc / (2 * $M_PI))
endop

; G never filled: bit-identical to strlosc (coupled, beta != 0)
instr 1
    amp:k[] = fillarray(1, 1)
    freq:k[] = fillarray(440, 441)
    lam:k[] = fillarray(50, 50)
    beta:k[] = fillarray(3, 3)
    W:k[][] init 2, 2
    W[0][1] = 1
    W[1][0] = 1
    a0:i[] = fillarray(1, 1)
    ph:i[] = fillarray(0, 3)
    F:a[] init 1
    F[0] = poscil(1, 441)
    G:k[][] init 0
    r1:a[], i1:a[] = strlfosc(amp, freq, lam, beta, W, 5, F, G, a0, ph)
    r2:a[], i2:a[] = strlosc(amp, freq, lam, beta, W, 5, a0, ph)
    d:a = abs(r1[0] - r2[0]) + abs(i1[0] - i2[0]) + abs(r1[1] - r2[1]) + abs(i1[1] - i2[1])
    if rms(d) != 0 then
        printks("[FAIL] empty G differs from strlosc\n", 0)
        exitnowk(-1)
    endif
endin

; G empty at init, filled after the opcode with a gain of 30
; (above the entrainment threshold 4*pi): locked at 441 Hz.
; W stays empty: no coupling, and no error from it.
instr 2
    amp:k[] = fillarray(1)
    freq:k[] = fillarray(440)
    lam:k[] = fillarray(50)
    beta:k[] = fillarray(0)
    W:k[][] init 0
    a0:i[] = fillarray(1)
    ph:i[] = fillarray(0)
    F:a[] init 1
    F[0] = poscil(1, 441)
    G:k[][] init 0
    re:a[], im:a[] = strlfosc(amp, freq, lam, beta, W, 5, F, G, a0, ph)
    src:k[][] init 1, 1
    src[0][0] = 30
    G = src
    mf:k = meanfreq(re[0], im[0])
    if timeinsts() > 2.05 && abs(mf - 441) > 1e-3 then
        printks("[FAIL] G filled after init: mean frequency %f, expected 441\n", 0, mf)
        exitnowk(-1)
    endif
endin

instr 99
    prints("[PASS] strlfosc coupled empty init\n")
endin
</CsInstruments>
<CsScore>
i1  0   0.5
i2  0   2.1
i99 2.2 0
</CsScore>
</CsoundSynthesizer>
