<CsTest>
description = "transeg handles wide spans and transegr preserves exact count rounding"

[expect]
exit = 0
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 8000
ksmps = 1
nchnls = 1
0dbfs = 1
gkChecks init 0

opcode Curve, k, kk
  kTime, kCurve xin
  if abs(kCurve) < 1e-6 then
    kWeight = kTime
  elseif kCurve > 0 then
    kWeight = (exp(kCurve*(kTime-1))-exp(-kCurve))/(1-exp(-kCurve))
  else
    kWeight = (1-exp(kCurve*kTime))/(1-exp(kCurve))
  endif
  xout kWeight
endop

instr 1
  kPlain transeg -2e38, .015625, p4, 2e38
  aPlain transeg -2e38, .015625, p4, 2e38
  kBreak transegb -2e38, .015625, p4, 2e38
  aBreak transegb -2e38, .015625, p4, 2e38
  kRelease transegr -2e38, .015625, p4, 2e38, .015625, -p4, -2e38
  aRelease transegr -2e38, .015625, p4, 2e38, .015625, -p4, -2e38
  kPlainAudio downsamp aPlain
  kBreakAudio downsamp aBreak
  kReleaseAudio downsamp aRelease
  kSample init 0
  kTail init 0
  kReleasing release
  kAttackWeight Curve min(kSample/125, 1), p4
  kExpected = -2 + 4*kAttackWeight
  if kReleasing == 0 then
    kExpectedRelease = kExpected
  else
    kTailWeight Curve min(kTail/125, 1), -p4
    kExpectedRelease = 2 - 4*kTailWeight
    kTail += 1
  endif
  kError = abs(kPlain/1e38-kExpected) + abs(kPlainAudio/1e38-kExpected) + \
    abs(kBreak/1e38-kExpected) + abs(kBreakAudio/1e38-kExpected) + \
    abs(kRelease/1e38-kExpectedRelease) + abs(kReleaseAudio/1e38-kExpectedRelease)
  if !(kError < .00004) then
    printks "Wide transeg curve %g at sample %d has normalized error %g\n", 0, p4, kSample, kError
    exitnowk -1
  endif
  if kTail == 126 then
    gkChecks += 1
  endif
  kSample += 1
endin

instr 2
  kRelease transegr 0, p4, 0, 1, .015625, 0, 0
  aRelease transegr 0, p4, 0, 1, .015625, 0, 0
  kAudio downsamp aRelease
  kSample init 0
  if kSample < 10 then
    kControlExpected = min(kSample/p5, 1)
    kAudioExpected = min(kSample/p6, 1)
    if !(abs(kRelease-kControlExpected) < 1e-6 && abs(kAudio-kAudioExpected) < 1e-6) then
      printks "Transegr count rounding at sample %d expected %g/%g, got %g/%g\n", 0, \
        kSample, kControlExpected, kAudioExpected, kRelease, kAudio
      exitnowk -1
    endif
  elseif kSample == 10 then
    gkChecks += 1
  endif
  kSample += 1
endin

instr 99
  if i(gkChecks) != 9 then
    prints "Wide transeg and duration rounding checks did not complete\n"
    exitnow -1
  endif
endin
</CsInstruments>
<CsScore>
i 1 0 .03125 0
i 1 0 .03125 1e-20
i 1 0 .03125 -1e-20
i 1 0 .03125 4
i 1 0 .03125 -4
i 1 0 .03125 80
i 1 0 .03125 -80
; These binary32 durations produce exact counts just below 2.5 and 5.
i 2 0 .03125 0.0003124999930150806904 2 2
i 2 0 .03125 0.0006249999860301613808 4 5
i 99 .06 .002
e
</CsScore>
</CsoundSynthesizer>
