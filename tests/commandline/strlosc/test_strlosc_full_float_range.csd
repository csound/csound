<CsTest>
description = "strlosc: long-running phase, weak radial attraction and radial extremes"
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n
</CsOptions>
<CsInstruments>
sr = 48000
ksmps = 64
nchnls = 1
0dbfs = 1

instr 1
    ; This phase step is smaller than the spacing of either initial component.
    iFreq = 1e-5
    iPhase = 0.75
    aRe, aIm strlosc 1, iFreq, 0, 0, 0.5, iPhase
    kRe downsamp aRe
    kIm downsamp aIm
    kTime = timeinsts() - ksmps / sr
    kPhase = taninv2(kIm, kRe)
    if kTime > 7 && (abs(kPhase - (iPhase + 2 * $M_PI * iFreq * kTime)) > 1e-6 || abs(sqrt(kRe * kRe + kIm * kIm) - 0.5) > 1e-6) then
        printks "[FAIL] slow rotation has phase %f and radius %f\n", 0, kPhase, sqrt(kRe * kRe + kIm * kIm)
        exitnowk -1
    endif
endin

instr 2
    ; exp(-2*lambda/sr) rounds to one in binary32 at this rate.
    iLambda = 1e-4
    aRe, aIm strlosc 1, 0, iLambda, 0, 0.5, 0
    kRe downsamp aRe
    kTime = timeinsts() - ksmps / sr
    kExpected = 0.5 / sqrt(0.25 + 0.75 * exp(-2 * iLambda * kTime))
    if kTime > 7 && abs(kRe - kExpected) > 1e-6 then
        printks "[FAIL] weak radial step gave %f instead of %f\n", 0, kRe, kExpected
        exitnowk -1
    endif
endin

instr 3
    ; Neither squared radius is representable as a normal binary32 value.
    iTarget = p4
    aRe, aIm strlosc iTarget, 0, 40, 0, iTarget * 0.5, 0
    kRe downsamp aRe
    kTime timeinsts
    if kTime > 0.3 && abs(kRe / iTarget - 1) > 1e-4 then
        printks "[FAIL] scaled radial step gave %f times its target\n", 0, kRe / iTarget
        exitnowk -1
    endif
endin

instr 4
    aForce = 1
    iGain = 1e-5
    aRe, aIm strlfosc 1, 0, 0, 0, aForce, iGain, 0.5, 0
    kRe downsamp aRe
    kTime = timeinsts() - ksmps / sr
    if kTime > 1.5 && abs(kRe - (0.5 + iGain * kTime)) > 1e-6 then
        printks "[FAIL] small forcing step gave %f instead of %f\n", 0, kRe, 0.5 + iGain * kTime
        exitnowk -1
    endif
endin
instr 5
    iFreq = 1e-5
    aRe, aIm strlosc 1, iFreq, 0, 0, 1, 0
    kFirst vaget 1, aIm
    if timeinstk() == 1 && !(abs(kFirst / (2 * $M_PI * iFreq / sr) - 1) < 1e-5) then
        printks "[FAIL] first sub-tick rotation produced %g\n", 0, kFirst
        exitnowk -1
    endif
endin
instr 6
    ; A rounded exponential gives a zero denominator at this input.
    aRe, aIm strlosc 1, 0, -6904.36962890625, 0, 2, 0
    kSecond vaget 1, aRe
    if !(kSecond > 14770 && kSecond < 14780) then
        printks "[FAIL] radial update near divergence produced %g\n", 0, kSecond
        exitnowk -1
    endif
endin
</CsInstruments>
<CsScore>
i1 0 8
i2 0 8
i3 0 0.4 1e20
i3 0 0.4 1e-20
i4 0 2
i5 0 0.01
i6 0 0.001333333
</CsScore>
</CsoundSynthesizer>
