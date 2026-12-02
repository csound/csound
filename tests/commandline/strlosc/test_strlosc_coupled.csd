<CsTest>
description = "strlosc array variant: sync threshold, independent bank, muted oscillator, reset, enable"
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
; strlosc array variant test
;
; Two oscillators at 440 and 441 Hz (dw = 2*pi rad/s) with
; symmetric weights W = [[0,1],[1,0]] and lambda = 50:
;   - they lock when K >= dw/2 = pi
;   - locked phase difference: asin(dw / (2K))
;   - locked radius: sqrt(1 + K * (cos(phi) - 1) / lambda)
; Every check reads the first sample of each block (downsamp).
; ============================================================

; phase of z1 relative to z0
opcode dphase(re0:k, im0:k, re1:k, im1:k):k
    xout(taninv2(im1 * re0 - re1 * im0, re1 * re0 + im1 * im0))
endop

; above threshold (K = 5): phase locks, radius settles below 1
instr 1
    amp:k[] = fillarray(1, 1)
    freq:k[] = fillarray(440, 441)
    lam:k[] = fillarray(50, 50)
    beta:k[] = fillarray(0, 0)
    W:k[][] init 2, 2
    W[0][1] = 1
    W[1][0] = 1
    a0:i[] = fillarray(1, 1)
    ph:i[] = fillarray(0, 3)
    re:a[], im:a[] = strlosc(amp, freq, lam, beta, W, 5, a0, ph)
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

; below threshold (K = 2): phase keeps drifting through the circle
instr 2
    amp:k[] = fillarray(1, 1)
    freq:k[] = fillarray(440, 441)
    lam:k[] = fillarray(50, 50)
    beta:k[] = fillarray(0, 0)
    W:k[][] init 2, 2
    W[0][1] = 1
    W[1][0] = 1
    a0:i[] = fillarray(1, 1)
    ph:i[] = fillarray(0, 3)
    re:a[], im:a[] = strlosc(amp, freq, lam, beta, W, 2, a0, ph)
    d:k = dphase(downsamp(re[0]), downsamp(im[0]), downsamp(re[1]), downsamp(im[1]))
    dmin:k init 10
    dmax:k init -10
    t:k = timeinsts()
    if t > 0.5 then
        dmin = min(dmin, d)
        dmax = max(dmax, d)
    endif
    if t > 2.4 && dmax - dmin < 3 then
        printks("[FAIL] below threshold the phase locked: range %f\n", 0, dmax - dmin)
        exitnowk(-1)
    endif
endin

; W = 0 with K != 0: independent oscillators on their own limit cycle
instr 3
    amp:k[] = fillarray(0.7, 0.4)
    freq:k[] = fillarray(440, 330)
    lam:k[] = fillarray(10, 10)
    beta:k[] = fillarray(0, 0)
    W:k[][] init 2, 2
    a0:i[] = fillarray(0.2, 0.2)
    ph:i[] = fillarray(0, 0)
    re:a[], im:a[] = strlosc(amp, freq, lam, beta, W, 5, a0, ph)
    x0:k = downsamp(re[0])
    y0:k = downsamp(im[0])
    x1:k = downsamp(re[1])
    y1:k = downsamp(im[1])
    px0:k init 0
    py0:k init 0
    px1:k init 0
    py1:k init 0
    istep0:i = 2 * $M_PI * 440 * ksmps / sr
    istep1:i = 2 * $M_PI * 330 * ksmps / sr
    if timeinsts() > 1 then
        r0:k = sqrt(x0 * x0 + y0 * y0)
        r1:k = sqrt(x1 * x1 + y1 * y1)
        if abs(r0 - 0.7) > 1e-4 || abs(r1 - 0.4) > 1e-4 then
            printks("[FAIL] independent radii %f %f, expected 0.7 0.4\n", 0, r0, r1)
            exitnowk(-1)
        endif
        s0:k = dphase(px0, py0, x0, y0)
        s1:k = dphase(px1, py1, x1, y1)
        if abs(s0 - istep0) > 1e-6 || abs(s1 - istep1) > 1e-6 then
            printks("[FAIL] independent phase steps %f %f, expected %f %f\n", 0, s0, s1, istep0, istep1)
            exitnowk(-1)
        endif
    endif
    px0 = x0
    py0 = y0
    px1 = x1
    py1 = y1
endin

; amp = 0: silent and disconnected. Oscillator 1 is muted inside an
; all-to-all triangle, so 0 and 2 must lock exactly as in instr 1.
instr 4
    amp:k[] = fillarray(1, 0, 1)
    freq:k[] = fillarray(440, 600, 441)
    lam:k[] = fillarray(50, 50, 50)
    beta:k[] = fillarray(0, 0, 0)
    W:k[][] init 3, 3
    W[0][1] = 1
    W[0][2] = 1
    W[1][0] = 1
    W[1][2] = 1
    W[2][0] = 1
    W[2][1] = 1
    a0:i[] = fillarray(1, 1, 1)
    ph:i[] = fillarray(0, 1, 3)
    re:a[], im:a[] = strlosc(amp, freq, lam, beta, W, 5, a0, ph)
    s1re:a = re[1]
    s1im:a = im[1]
    if rms(s1re) != 0 || rms(s1im) != 0 then
        printks("[FAIL] muted oscillator not silent\n", 0)
        exitnowk(-1)
    endif
    x0:k = downsamp(re[0])
    y0:k = downsamp(im[0])
    x2:k = downsamp(re[2])
    y2:k = downsamp(im[2])
    d:k = dphase(x0, y0, x2, y2)
    r0:k = sqrt(x0 * x0 + y0 * y0)
    iphi:i = sininv(2 * $M_PI / (2 * 5))
    irad:i = sqrt(1 + 5 * (cos(iphi) - 1) / 50)
    if timeinsts() > 1.5 && (abs(d - iphi) > 1e-3 || abs(r0 - irad) > 1e-3) then
        printks("[FAIL] muted oscillator still coupled: phase %f radius %f\n", 0, d, r0)
        exitnowk(-1)
    endif
endin

; reset: edge triggered, every oscillator back to its amp0/phs
instr 5
    amp:k[] = fillarray(1, 1)
    freq:k[] = fillarray(440, 441)
    lam:k[] = fillarray(50, 50)
    beta:k[] = fillarray(0, 0)
    W:k[][] init 2, 2
    W[0][1] = 1
    W[1][0] = 1
    a0:i[] = fillarray(0.5, 0.8)
    ph:i[] = fillarray(0, 1)
    kreset:k = timeinsts() >= 0.5 ? 1 : 0
    prev:k init 0
    re:a[], im:a[] = strlosc(amp, freq, lam, beta, W, 5, a0, ph, 1, kreset)
    x0:k = downsamp(re[0])
    y0:k = downsamp(im[0])
    x1:k = downsamp(re[1])
    y1:k = downsamp(im[1])
    if kreset == 1 && prev == 0 then
        if abs(x0 - 0.5) > 1e-12 || abs(y0) > 1e-12 ||
           abs(x1 - 0.8 * cos(1)) > 1e-12 || abs(y1 - 0.8 * sin(1)) > 1e-12 then
            printks("[FAIL] reset state (%f, %f) (%f, %f)\n", 0, x0, y0, x1, y1)
            exitnowk(-1)
        endif
    endif
    prev = kreset
endin

; enable = 0: every oscillator frozen, outputs hold their last value
instr 6
    amp:k[] = fillarray(1, 1)
    freq:k[] = fillarray(440, 441)
    lam:k[] = fillarray(50, 50)
    beta:k[] = fillarray(0, 0)
    W:k[][] init 2, 2
    W[0][1] = 1
    W[1][0] = 1
    a0:i[] = fillarray(1, 1)
    ph:i[] = fillarray(0, 3)
    t:k = timeinsts()
    kenable:k = (t >= 0.5 && t < 0.8) ? 0 : 1
    re:a[], im:a[] = strlosc(amp, freq, lam, beta, W, 5, a0, ph, kenable)
    x0:k = downsamp(re[0])
    x1:k = downsamp(re[1])
    px0:k init 0
    px1:k init 0
    pen:k init 1
    if kenable == 0 && pen == 0 && (x0 != px0 || x1 != px1) then
        printks("[FAIL] disabled outputs moved\n", 0)
        exitnowk(-1)
    endif
    if t > 0.9 && x0 == px0 && x1 == px1 then
        printks("[FAIL] outputs still frozen after re-enable\n", 0)
        exitnowk(-1)
    endif
    px0 = x0
    px1 = x1
    pen = kenable
endin

instr 99
    prints("[PASS] strlosc coupled\n")
endin
</CsInstruments>
<CsScore>
i1  0   2.5
i2  0   2.5
i3  0   1.2
i4  0   2.5
i5  0   1.0
i6  0   1.0
i99 2.6 0
</CsScore>
</CsoundSynthesizer>
