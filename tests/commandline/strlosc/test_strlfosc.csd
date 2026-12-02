<CsTest>
description = "strlfosc: gain 0 equals strlosc, entrainment above/below threshold, amp 0, enable"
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
; strlfosc (single) test
;
; An oscillator at 440 Hz (A = 1) driven by a sinusoid of
; amplitude E at 441 Hz locks to 441 Hz when, approximately,
;   2*pi*|441 - 440| <= E / (2*A)  ->  E >= 4*pi ~ 12.6
; The mean frequency is measured over [1, 2] s by summing the
; phase advance between the first samples of consecutive blocks.
; ============================================================

; phase advance between two complex samples
opcode dphase(re0:k, im0:k, re1:k, im1:k):k
    xout(taninv2(im1 * re0 - re1 * im0, re1 * re0 + im1 * im0))
endop

; mean frequency of (re, im) over [1, 2] s, valid after 2 s.
; Kahan-compensated sum: with float samples a plain running sum
; of ~1500 equal phase steps drifts by several mHz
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

; gain = 0: bit-identical to strlosc
instr 1
    f:a = poscil(1, 441)
    r1:a, i1:a = strlfosc(0.7, 440, 10, 3, f, 0, 0.2, 1)
    r2:a, i2:a = strlosc(0.7, 440, 10, 3, 0.2, 1)
    d:a = abs(r1 - r2) + abs(i1 - i2)
    if rms(d) != 0 then
        printks("[FAIL] gain 0 differs from strlosc\n", 0)
        exitnowk(-1)
    endif
endin

; above threshold (E = 30): locked at 441 Hz
instr 2
    f:a = poscil(1, 441)
    re:a, im:a = strlfosc(1, 440, 50, 0, f, 30)
    mf:k = meanfreq(re, im)
    if timeinsts() > 2.05 && abs(mf - 441) > 1e-3 then
        printks("[FAIL] gain 30 mean frequency %f, expected 441\n", 0, mf)
        exitnowk(-1)
    endif
endin

; below threshold (E = 5): not locked, runs well below 441 Hz
instr 3
    f:a = poscil(1, 441)
    re:a, im:a = strlfosc(1, 440, 50, 0, f, 5)
    mf:k = meanfreq(re, im)
    if timeinsts() > 2.05 && abs(mf - 441) < 0.5 then
        printks("[FAIL] gain 5 locked: mean frequency %f\n", 0, mf)
        exitnowk(-1)
    endif
endin

; amp = 0: silent even when forced
instr 4
    f:a = poscil(1, 441)
    re:a, im:a = strlfosc(0, 440, 50, 0, f, 30, 0.5, 0)
    if rms(re) != 0 || rms(im) != 0 then
        printks("[FAIL] amp 0 forced oscillator not silent\n", 0)
        exitnowk(-1)
    endif
endin

; enable = 0: frozen even when forced
instr 5
    t:k = timeinsts()
    kenable:k = (t >= 0.5 && t < 0.8) ? 0 : 1
    f:a = poscil(1, 441)
    re:a, im:a = strlfosc(1, 440, 50, 0, f, 30, 1, 0, kenable)
    x:k = downsamp(re)
    y:k = downsamp(im)
    px:k init 0
    py:k init 0
    pen:k init 1
    if kenable == 0 && pen == 0 && (x != px || y != py) then
        printks("[FAIL] disabled forced output moved\n", 0)
        exitnowk(-1)
    endif
    if t > 0.9 && x == px && y == py then
        printks("[FAIL] forced output still frozen after re-enable\n", 0)
        exitnowk(-1)
    endif
    px = x
    py = y
    pen = kenable
endin

instr 99
    prints("[PASS] strlfosc\n")
endin
</CsInstruments>
<CsScore>
i1  0   1.0
i2  0   2.1
i3  0   2.1
i4  0   0.2
i5  0   1.0
i99 2.2 0
</CsScore>
</CsoundSynthesizer>
