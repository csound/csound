<CsTest>
description = "strlosc: limit cycle radius/frequency, lambda sign, amp 0, reset, enable"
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
; strlosc test
;
; Every check reads the first sample of each block (downsamp),
; so consecutive k-values are exactly ksmps samples apart and the
; phase advance per k-cycle on the limit cycle is
; 2*pi*freq*ksmps/sr.
; ============================================================

; phase advance between two k-cycles, from two complex samples
opcode dphase(re0:k, im0:k, re1:k, im1:k):k
    xout(taninv2(im1 * re0 - re1 * im0, re1 * re0 + im1 * im0))
endop

; i-rate variant: converges to radius amp at frequency freq
instr 1
    re:a, im:a = strlosc(0.7, 440, 10, 0, 0.2, 0)
    x:k = downsamp(re)
    y:k = downsamp(im)
    px:k init 0
    py:k init 0
    r:k = sqrt(x * x + y * y)
    expected:i = 2 * $M_PI * 440 * ksmps / sr
    if timeinsts() > 1 then
        if abs(r - 0.7) > 1e-4 then
            printks("[FAIL] strlosc.ai radius %f, expected 0.7\n", 0, r)
            exitnowk(-1)
        endif
        d:k = dphase(px, py, x, y)
        if abs(d - expected) > 1e-6 then
            printks("[FAIL] strlosc.ai phase step %f, expected %f\n", 0, d, expected)
            exitnowk(-1)
        endif
    endif
    px = x
    py = y
endin

; k-rate variant, beta != 0: on the limit cycle beta must not
; change the radius nor the frequency
instr 2
    kamp:k = 0.7
    kfreq:k = 440
    klam:k = 10
    kbeta:k = 50
    re:a, im:a = strlosc(kamp, kfreq, klam, kbeta, 0.2, 0)
    x:k = downsamp(re)
    y:k = downsamp(im)
    px:k init 0
    py:k init 0
    r:k = sqrt(x * x + y * y)
    expected:i = 2 * $M_PI * 440 * ksmps / sr
    if timeinsts() > 1 then
        if abs(r - 0.7) > 1e-4 then
            printks("[FAIL] strlosc.ak radius %f, expected 0.7\n", 0, r)
            exitnowk(-1)
        endif
        d:k = dphase(px, py, x, y)
        if abs(d - expected) > 1e-6 then
            printks("[FAIL] strlosc.ak phase step %f, expected %f\n", 0, d, expected)
            exitnowk(-1)
        endif
    endif
    px = x
    py = y
endin

; lambda = 0: pure rotation, the radius stays at amp_init
instr 3
    re:a, im:a = strlosc(1, 440, 0, 0, 0.5, 0)
    x:k = downsamp(re)
    y:k = downsamp(im)
    r:k = sqrt(x * x + y * y)
    if abs(r - 0.5) > 1e-9 then
        printks("[FAIL] lambda 0 radius %f, expected 0.5\n", 0, r)
        exitnowk(-1)
    endif
endin

; lambda < 0: damped, decays towards 0
instr 4
    re:a, im:a = strlosc(1, 440, -20, 0, 0.5, 0)
    x:k = downsamp(re)
    y:k = downsamp(im)
    r:k = sqrt(x * x + y * y)
    if timeinsts() > 0.5 && r > 1e-3 then
        printks("[FAIL] lambda < 0 radius %f, expected decay\n", 0, r)
        exitnowk(-1)
    endif
endin

; amp = 0: silent output, never NaN
instr 5
    re:a, im:a = strlosc(0, 440, 10, 0, 0.5, 0)
    sre:k = rms(re)
    sim:k = rms(im)
    if sre != 0 || sim != 0 then
        printks("[FAIL] amp 0 not silent: rms %f %f\n", 0, sre, sim)
        exitnowk(-1)
    endif
endin

; reset: edge triggered, restores amp_init and phase_init once
; even though kreset stays high
instr 6
    kreset:k = timeinsts() >= 0.5 ? 1 : 0
    prev:k init 0
    re:a, im:a = strlosc(0.7, 440, 10, 0, 0.2, 0, 1, kreset)
    x:k = downsamp(re)
    y:k = downsamp(im)
    r:k = sqrt(x * x + y * y)
    if kreset == 1 && prev == 0 then
        if abs(x - 0.2) > 1e-12 || abs(y) > 1e-12 then
            printks("[FAIL] reset state %f %f, expected 0.2 0\n", 0, x, y)
            exitnowk(-1)
        endif
    endif
    if timeinsts() > 1.4 && abs(r - 0.7) > 1e-4 then
        printks("[FAIL] reset retriggered while held high: radius %f\n", 0, r)
        exitnowk(-1)
    endif
    prev = kreset
endin

; enable = 0: state frozen, output holds its last value
instr 7
    t:k = timeinsts()
    kenable:k = (t >= 0.5 && t < 0.8) ? 0 : 1
    re:a, im:a = strlosc(0.7, 440, 10, 0, 0.2, 0, kenable)
    x:k = downsamp(re)
    y:k = downsamp(im)
    px:k init 0
    py:k init 0
    pen:k init 1
    if kenable == 0 && pen == 0 then
        if x != px || y != py then
            printks("[FAIL] disabled output moved: %f %f -> %f %f\n", 0, px, py, x, y)
            exitnowk(-1)
        endif
        last:k = vaget(ksmps - 1, re)
        if last != x then
            printks("[FAIL] disabled block not constant: %f vs %f\n", 0, last, x)
            exitnowk(-1)
        endif
    endif
    if t > 0.9 && x == px && y == py then
        printks("[FAIL] output still frozen after re-enable\n", 0)
        exitnowk(-1)
    endif
    px = x
    py = y
    pen = kenable
endin

instr 99
    prints("[PASS] strlosc\n")
endin
</CsInstruments>
<CsScore>
i1  0   1.2
i2  0   1.2
i3  0   0.5
i4  0   0.6
i5  0   0.2
i6  0   1.5
i7  0   1.0
i99 1.6 0
</CsScore>
</CsoundSynthesizer>
