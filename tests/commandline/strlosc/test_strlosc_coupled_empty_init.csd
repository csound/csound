<CsTest>
description = "strlosc array variant: W and the k-rate parameters may be empty at init; an empty W means no coupling"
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
; A k-array whose producer fills it only at perf is still empty
; when strlosc runs its init pass. Here the arrays are declared
; empty (init 0) and filled by an assignment placed after the
; opcode, so strlosc sees them empty at init and filled at perf.
; ============================================================

; phase of z1 relative to z0
opcode dphase(re0:k, im0:k, re1:k, im1:k):k
    xout(taninv2(im1 * re0 - re1 * im0, re1 * re0 + im1 * im0))
endop

; W never filled, K != 0: no coupling, bit-identical to K = 0
instr 1
    amp:k[] = fillarray(1, 1)
    freq:k[] = fillarray(440, 441)
    lam:k[] = fillarray(50, 50)
    beta:k[] = fillarray(3, 3)
    a0:i[] = fillarray(1, 1)
    ph:i[] = fillarray(0, 3)
    W:k[][] init 0
    W0:k[][] init 2, 2
    r1:a[], i1:a[] = strlosc(amp, freq, lam, beta, W, 5, a0, ph)
    r2:a[], i2:a[] = strlosc(amp, freq, lam, beta, W0, 0, a0, ph)
    d:a = abs(r1[0] - r2[0]) + abs(i1[0] - i2[0]) + abs(r1[1] - r2[1]) + abs(i1[1] - i2[1])
    if rms(d) != 0 then
        printks("[FAIL] empty W differs from uncoupled strlosc\n", 0)
        exitnowk(-1)
    endif
endin

; amp, freq, lambda, beta and W all empty at init, filled after
; the opcode: same locked phase and radius as a W filled at init
; (440 / 441 Hz, K = 5, lambda = 50; see test_strlosc_coupled.csd)
instr 2
    amp:k[] init 0
    freq:k[] init 0
    lam:k[] init 0
    beta:k[] init 0
    W:k[][] init 0
    a0:i[] = fillarray(1, 1)
    ph:i[] = fillarray(0, 3)
    re:a[], im:a[] = strlosc(amp, freq, lam, beta, W, 5, a0, ph)
    src:k[][] init 2, 2
    src[0][1] = 1
    src[1][0] = 1
    W = src
    amp = fillarray(1, 1)
    freq = fillarray(440, 441)
    lam = fillarray(50, 50)
    beta = fillarray(0, 0)
    x0:k = downsamp(re[0])
    y0:k = downsamp(im[0])
    x1:k = downsamp(re[1])
    y1:k = downsamp(im[1])
    d:k = dphase(x0, y0, x1, y1)
    r0:k = sqrt(x0 * x0 + y0 * y0)
    r1:k = sqrt(x1 * x1 + y1 * y1)
    iphi:i = sininv(2 * $M_PI / (2 * 5))
    irad:i = sqrt(1 + 5 * (cos(iphi) - 1) / 50)
    if timeinsts() > 1.5 then
        if abs(d - iphi) > 1e-3 then
            printks("[FAIL] locked phase %f, expected %f\n", 0, d, iphi)
            exitnowk(-1)
        endif
        if abs(r0 - irad) > 1e-3 || abs(r1 - irad) > 1e-3 then
            printks("[FAIL] locked radius %f %f, expected %f\n", 0, r0, r1, irad)
            exitnowk(-1)
        endif
    endif
endin

instr 99
    prints("[PASS] strlosc coupled empty init\n")
endin
</CsInstruments>
<CsScore>
i1  0   0.5
i2  0   2.0
i99 2.1 0
</CsScore>
</CsoundSynthesizer>
