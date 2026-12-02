<CsTest>
description = "strlfosc array variant: G routing, one source to many, G = 0 equals strlosc, k-rate gains"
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
; strlfosc array variant test
;
; F holds M sources, G is N x M: G[n][m] is how strongly
; oscillator n receives source m. With A = 1 and 1 Hz of
; detuning a gain of 30 is well above the entrainment threshold
; (4*pi ~ 12.6), so a forced oscillator runs at the source
; frequency. Mean frequencies are measured over [1, 2] s.
; ============================================================

; phase advance between two complex samples
opcode dphase(re0:k, im0:k, re1:k, im1:k):k
    xout(taninv2(im1 * re0 - re1 * im0, re1 * re0 + im1 * im0))
endop

; mean frequency of every oscillator over [t0, t0 + 1] s.
; Kahan-compensated sum: with float samples a plain running sum
; of ~1500 equal phase steps drifts by several mHz
opcode meanfreq(re:a[], im:a[], N:i, t0:i):k[]
    acc:k[] init N
    comp:k[] init N
    px:k[] init N
    py:k[] init N
    t:k = timeinsts()
    n:k = 0
    while n < N do
        x:k = vaget(0, re[n])
        y:k = vaget(0, im[n])
        if t > t0 && t <= t0 + 1 then
            dy:k = dphase(px[n], py[n], x, y) - comp[n]
            sum:k = acc[n] + dy
            comp[n] = (sum - acc[n]) - dy
            acc[n] = sum
        endif
        px[n] = x
        py[n] = y
        n += 1
    od
    xout(acc / (2 * $M_PI))
endop

; routing: sources F[0] = 441 Hz and F[1] = 300 Hz, crossed on purpose
; (G = [[0,30],[30,0],[0,0]]) so that source index != oscillator index:
; osc0 (300.5) <- F[1] -> 300, osc1 (440) <- F[0] -> 441,
; osc2 unforced stays at 440
instr 1
    amp:k[] = fillarray(1, 1, 1)
    freq:k[] = fillarray(300.5, 440, 440)
    lam:k[] = fillarray(50, 50, 50)
    beta:k[] = fillarray(0, 0, 0)
    W:k[][] init 3, 3
    a0:i[] = fillarray(1, 1, 1)
    ph:i[] = fillarray(0, 0, 0)
    F:a[] init 2
    F[0] = poscil(1, 441)
    F[1] = poscil(1, 300)
    G:k[][] init 3, 2
    G[0][1] = 30
    G[1][0] = 30
    re:a[], im:a[] = strlfosc(amp, freq, lam, beta, W, 0, F, G, a0, ph)
    mf:k[] = meanfreq(re, im, 3, 1)
    if timeinsts() > 2.05 then
        if abs(mf[0] - 300) > 1e-3 || abs(mf[1] - 441) > 1e-3 || abs(mf[2] - 440) > 1e-6 then
            printks("[FAIL] routing: %f %f %f, expected 300 441 440\n", 0, mf[0], mf[1], mf[2])
            exitnowk(-1)
        endif
    endif
endin

; one source to every oscillator: M = 1, G is a column
instr 2
    amp:k[] = fillarray(1, 1, 1)
    freq:k[] = fillarray(440, 440.5, 441.5)
    lam:k[] = fillarray(50, 50, 50)
    beta:k[] = fillarray(0, 0, 0)
    W:k[][] init 3, 3
    a0:i[] = fillarray(1, 1, 1)
    ph:i[] = fillarray(0, 1, 2)
    F:a[] init 1
    F[0] = poscil(1, 441)
    G:k[][] init 3, 1
    G[0][0] = 30
    G[1][0] = 30
    G[2][0] = 30
    re:a[], im:a[] = strlfosc(amp, freq, lam, beta, W, 0, F, G, a0, ph)
    mf:k[] = meanfreq(re, im, 3, 1)
    if timeinsts() > 2.05 then
        if abs(mf[0] - 441) > 1e-3 || abs(mf[1] - 441) > 1e-3 || abs(mf[2] - 441) > 1e-3 then
            printks("[FAIL] one source: %f %f %f, expected 441\n", 0, mf[0], mf[1], mf[2])
            exitnowk(-1)
        endif
    endif
endin

; G = 0: bit-identical to strlosc (coupled, beta != 0)
instr 3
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
    G:k[][] init 2, 1
    r1:a[], i1:a[] = strlfosc(amp, freq, lam, beta, W, 5, F, G, a0, ph)
    r2:a[], i2:a[] = strlosc(amp, freq, lam, beta, W, 5, a0, ph)
    d:a = abs(r1[0] - r2[0]) + abs(i1[0] - i2[0]) + abs(r1[1] - r2[1]) + abs(i1[1] - i2[1])
    if rms(d) != 0 then
        printks("[FAIL] G = 0 differs from strlosc\n", 0)
        exitnowk(-1)
    endif
endin

; k-rate gains: G is 0 until 0.5 s, then 30 -> locked over [1.5, 2.5] s
instr 4
    amp:k[] = fillarray(1)
    freq:k[] = fillarray(440)
    lam:k[] = fillarray(50)
    beta:k[] = fillarray(0)
    W:k[][] init 1, 1
    a0:i[] = fillarray(1)
    ph:i[] = fillarray(0)
    F:a[] init 1
    F[0] = poscil(1, 441)
    G:k[][] init 1, 1
    G[0][0] = timeinsts() >= 0.5 ? 30 : 0
    re:a[], im:a[] = strlfosc(amp, freq, lam, beta, W, 0, F, G, a0, ph)
    early:k[] = meanfreq(re, im, 1, 0)
    late:k[] = meanfreq(re, im, 1, 1.5)
    t:k = timeinsts()
    if t < 0.5 && t > 0.01 then
        x:k = vaget(0, re[0])
        y:k = vaget(0, im[0])
        if abs(sqrt(x * x + y * y) - 1) > 1e-6 then
            printks("[FAIL] forced before gain was set: radius %f\n", 0, sqrt(x * x + y * y))
            exitnowk(-1)
        endif
    endif
    if t > 2.55 && abs(late[0] - 441) > 1e-3 then
        printks("[FAIL] k-rate gain: mean frequency %f, expected 441\n", 0, late[0])
        exitnowk(-1)
    endif
endin

instr 99
    prints("[PASS] strlfosc coupled\n")
endin
</CsInstruments>
<CsScore>
i1  0   2.1
i2  0   2.1
i3  0   1.0
i4  0   2.6
i99 2.7 0
</CsScore>
</CsoundSynthesizer>
