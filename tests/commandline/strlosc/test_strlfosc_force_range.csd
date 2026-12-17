<CsTest>
description = "strlosc and strlfosc preserve extreme impulses through radial scaling"

[expect]
exit = 0
output = ["strlfosc range ok"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 48000
ksmps = 8
nchnls = 1
0dbfs = 1

opcode sample_matches(actual:k, expected:i):void
    if !(abs(actual / expected - 1) < 0.00001) then
        printks "[FAIL] got %g, expected %g\n", 0, actual, expected
        exitnowk -1
    endif
endop

instr 1
    ; The forcing product overflows binary32, then the radial step damps it.
    aForce = 1e30
    aRe, aIm strlfosc 1, 0, 48000, 0, aForce, 1e30, 1, 0
    sample_matches vaget:k(1, aRe), 1.0754151
endin

instr 2
    ; The force is large enough to recover a gain step below the normal range.
    aForce = 1e30
    aRe, aIm strlfosc 1, 0, 0, 0, aForce, 1e-35, 0, 0
    sample_matches vaget:k(1, aRe), 1e-5 / sr
endin

instr 3
    kAmp[] fillarray 1
    kZero[] fillarray 0
    kLambda[] fillarray 48000
    kWeights[][] init 1, 1
    iStart[] fillarray 1
    iPhase[] fillarray 0
    aForce[] init 1
    aForce[0] = 1e30
    kGains[][] init 1, 1
    kGains[0][0] = 1e30
    aRe[], aIm[] strlfosc kAmp, kZero, kLambda, kZero, kWeights, 0, aForce, kGains, iStart, iPhase
    sample_matches vaget:k(1, aRe[0]), 1.0754151
endin

instr 4
    ; The first two products leave -2^94, 46 bits below either product.
    ; The third term cancels that residual, leaving only the last term.
    iLarge = 2^70
    iEps = 2^(-23)
    kAmp[] fillarray 1
    kZero[] fillarray 0
    kLambda[] fillarray 48000
    kWeights[][] init 1, 1
    iStart[] fillarray 0
    iPhase[] fillarray 0
    aForce[] init 4
    aForce[0] = iLarge * (1 - iEps)
    aForce[1] = iLarge
    aForce[2] = 2^94
    aForce[3] = 1
    kGains[][] init 1, 4
    kGains[0][0] = iLarge * (1 + iEps)
    kGains[0][1] = -iLarge
    kGains[0][2] = 1
    kGains[0][3] = 1
    aRe[], aIm[] strlfosc kAmp, kZero, kLambda, kZero, kWeights, 0, aForce, kGains, iStart, iPhase
    sample_matches vaget:k(1, aRe[0]), exp(1) / sr
endin

instr 5
    ; The same cancellation through the coupling matrix.
    iLarge = 2^70
    iEps = 2^(-23)
    kAmp[] fillarray 1, 1, 1, 1, 1
    kZero[] fillarray 0, 0, 0, 0, 0
    kLambda[] fillarray 48000, 0, 0, 0, 0
    kWeights[][] init 5, 5
    kWeights[0][1] = iLarge * (1 + iEps)
    kWeights[0][2] = -iLarge
    kWeights[0][3] = 2^94
    kWeights[0][4] = 1
    iStart[] fillarray 0, iLarge * (1 - iEps), iLarge, 1, 1
    iPhase[] fillarray 0, 0, 0, 0, 0
    aRe[], aIm[] strlosc kAmp, kZero, kLambda, kZero, kWeights, 1, iStart, iPhase
    sample_matches vaget:k(1, aRe[0]), exp(1) / sr
endin

instr 6
    ; The first block leaves a radius outside the sample range.
    ; Changing the target and lambda brings it back in the next block.
    kAmp = (timeinstk() == 1 ? 1e35 : 1)
    kLambda = (timeinstk() == 1 ? 1e-7 : 48000)
    kGain = (timeinstk() == 1 ? 1e30 : 0)
    aForce = 1e30
    aRe, aIm strlfosc kAmp, 0, kLambda, 0, aForce, kGain, 0, 0
    if timeinstk() == 2 then
        sample_matches vaget:k(1, aRe), 1.0754151
    endif
endin

instr 7
    ; A large coupling contribution cancels against the force mix.
    iLarge = 2^70
    kAmp[] fillarray 1, 1
    kZero[] fillarray 0, 0
    kLambda[] fillarray 48000, 0
    kWeights[][] init 2, 2
    kWeights[0][1] = iLarge
    iStart[] fillarray 0, iLarge
    iPhase[] fillarray 0, 0
    aForce[] init 1
    aForce[0] = iLarge
    kGains[][] init 2, 1
    kGains[0][0] = -iLarge
    aRe[], aIm[] strlfosc kAmp, kZero, kLambda, kZero, kWeights, 1, aForce, kGains, iStart, iPhase
    kSample vaget 1, aRe[0]
    if kSample != 0 then
        printks "[FAIL] cancelling force and coupling gave %g\n", 0, kSample
        exitnowk -1
    endif
endin

instr 99
    prints "strlfosc range ok\n"
endin
</CsInstruments>
<CsScore>
i1 0 0.000166667
i2 0 0.000166667
i3 0 0.000166667
i4 0 0.000166667
i5 0 0.000166667
i6 0 0.000333333
i7 0 0.000166667
i99 0.001 0.001
</CsScore>
</CsoundSynthesizer>
