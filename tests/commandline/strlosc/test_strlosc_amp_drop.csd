<CsTest>
description = "strlosc: a sudden amp drop far below the radius stays stable, per-oscillator lambda in the array variant"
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
; amp drops from 1 to 0.01 at 0.1 s. The radial rate is then
; lambda * (|z|^2 / A^2 - 1), about 1e4 * lambda: an explicit
; Euler step diverges even with a small lambda. The radius must
; stay finite, never exceed the starting radius 1 (with
; lambda > 0 it moves monotonically towards A) and settle on
; the new amp.
; ============================================================

; largest radius over the current block
opcode blockmax(re:a, im:a):k
    m:k = 0
    i:k = 0
    while i < ksmps do
        x:k = vaget(i, re)
        y:k = vaget(i, im)
        r:k = sqrt(x * x + y * y)
        if r != r then
            m = r
            i = ksmps
        else
            m = max(m, r)
            i += 1
        endif
    od
    xout(m)
endop

; single oscillator
instr 1
    kamp:k = timeinsts() < 0.1 ? 1 : 0.01
    re:a, im:a = strlosc(kamp, 440, 50, 0, 1, 0)
    m:k = blockmax(re, im)
    if m != m || m > 1 + 1e-6 then
        printks("[FAIL] single: radius %f after amp drop\n", 0, m)
        exitnowk(-1)
    endif
    if timeinsts() > 0.4 && abs(m - 0.01) > 1e-5 then
        printks("[FAIL] single: radius %f, expected 0.01\n", 0, m)
        exitnowk(-1)
    endif
endin

; array variant, uncoupled: osc0 with lambda 5000 settles within
; 50 ms of the drop, osc1 with lambda 1 is still at about 0.032
; (logistic solution for |z|^2), so each oscillator uses its own
; lambda
instr 2
    t:k = timeinsts()
    a:k = t < 0.1 ? 1 : 0.01
    amp:k[] = fillarray(a, a)
    freq:k[] = fillarray(440, 550)
    lam:k[] = fillarray(5000, 1)
    beta:k[] = fillarray(0, 0)
    W:k[][] init 2, 2
    a0:i[] = fillarray(1, 1)
    ph:i[] = fillarray(0, 1)
    re:a[], im:a[] = strlosc(amp, freq, lam, beta, W, 0, a0, ph)
    m0:k = blockmax(re[0], im[0])
    m1:k = blockmax(re[1], im[1])
    if m0 != m0 || m1 != m1 || m0 > 1 + 1e-6 || m1 > 1 + 1e-6 then
        printks("[FAIL] array: radius %f %f after amp drop\n", 0, m0, m1)
        exitnowk(-1)
    endif
    if t >= 0.15 && t < 0.15 + ksmps / sr then
        if abs(m0 - 0.01) > 1e-5 || m1 < 0.02 then
            printks("[FAIL] array: radius %f %f 50 ms after the drop, expected 0.01 and about 0.032\n", 0, m0, m1)
            exitnowk(-1)
        endif
    endif
endin

instr 99
    prints("[PASS] strlosc amp drop\n")
endin
</CsInstruments>
<CsScore>
i1  0   0.5
i2  0   0.3
i99 0.6 0
</CsScore>
</CsoundSynthesizer>
