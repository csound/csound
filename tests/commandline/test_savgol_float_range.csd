<CsTest>
description = "savgol preserves derivative and smoothing results across the binary32 range"

[expect]
exit = 0
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 44100
ksmps = 32
nchnls = 1
0dbfs = 1
gkChecks init 0

instr 1
  setksmps 1
  kCycle timeinstk
  if p4 == 0 then
    ; The first and last samples cancel after the much smaller centre
    ; sample has entered the running sum.
    kSignal = (kCycle == 1 ? 2^100 : kCycle == 2 ? 2^56 : -2^100)
    iWindow = 3
    iOrder = 0
    iDeriv = 0
    iDelta = 1
    kExpected = 2^56 / 3
  else
    ; The highest derivative of the interpolating fit is the finite
    ; difference. Its gain for an alternating signal is 2^20.
    iWindow = 21
    iOrder = 20
    iDeriv = 20
    kSign = (kCycle % 2 == 0 ? 1 : -1)
    if p4 == 1 then
      ; The scaled taps overflow binary32 but the convolution fits.
      iDelta = 2^-8
      kSignal = kSign * 2^-100
      kExpected = kSign * 2^80
    elseif p4 == 2 then
      ; The derivative must resolve the small alternating part of a DC signal.
      iDelta = 1
      kSignal = 0.25 + kSign * 2^-23
      kExpected = kSign * 0.125
    else
      ; After a constant window, a one-bit change enters the convolution.
      iDelta = 1
      kSignal = (kCycle == 25 ? 0.25 + 2^-25 : 0.25)
      if p4 == 4 then
        ; The 18th derivative is not the highest finite difference.
        ; Its newest tap is -3/4, from the exact discrete polynomial fit.
        iDeriv = 18
        kExpected = (kCycle == 25 ? -0.75 * 2^-25 : 0)
      else
        kExpected = (kCycle == 25 ? 2^-25 : 0)
      endif
    endif
  endif

  aSignal upsamp kSignal
  aFiltered savgol aSignal, iWindow, iOrder, iDeriv, iDelta
  kAudio downsamp aFiltered
  kControl savgol kSignal, iWindow, iOrder, iDeriv, iDelta
  if (p4 == 0 && kCycle == 3) || (p4 != 0 && kCycle >= 21 && kCycle <= 24) || (p4 >= 3 && kCycle == 25) then
    kTolerance = (kExpected == 0 ? 1e-10 : abs(kExpected) * 0.001)
    if !(abs(kAudio - kExpected) < kTolerance && abs(kControl - kExpected) < kTolerance) then
      printks "savgol range case %d: audio=%g control=%g expected=%g\n", 0, p4, kAudio, kControl, kExpected
      exitnowk(-1)
    endif
    gkChecks += 1
  endif
endin

instr 2
  setksmps 1
  iMat[][] savgolmat 141, 140, 2
  ; C(140,70)/2^140 is finite even though the unscaled tap exceeds FLT_MAX.
  ; The off-centre odd derivative tap comes from the discrete polynomial fit.
  if !(abs(iMat[140][70] / 0.0673132445486328 - 1) < 1e-6 && abs(iMat[97][100] / -215.03929058632187 - 1) < 1e-6) then
    prints "savgol matrix range: centre=%g off-centre=%g\n", iMat[140][70], iMat[97][100]
    exitnow(-1)
  endif

  kCycle timeinstk
  kSignal = (kCycle % 2 == 0 ? 0.125 : -0.125)
  aSignal upsamp kSignal
  aFiltered savgol aSignal, 141, 140, 140, 2
  kAudio downsamp aFiltered
  kControl savgol kSignal, 141, 140, 140, 2
  if kCycle >= 141 && kCycle <= 144 then
    if !(abs(kAudio - kSignal) < 1e-6 && abs(kControl - kSignal) < 1e-6) then
      printks "savgol high derivative: audio=%g control=%g expected=%g\n", 0, kAudio, kControl, kSignal
      exitnowk(-1)
    endif
    gkChecks += 1
  endif
endin

instr 9
  if i(gkChecks) != 23 then
    prints "savgol range checks did not complete: %d\n", i(gkChecks)
    exitnow(-1)
  endif
endin
</CsInstruments>
<CsScore>
i 1 0 .002 0
i 1 .01 .002 1
i 1 .02 .002 2
i 1 .03 .002 3
i 1 .04 .002 4
i 2 .05 .008
i 9 .06 .001
e
</CsScore>
</CsoundSynthesizer>
