<CsTest>
description = "lag handles a span beyond float range and follow2 retains a short release tail"

[expect]
exit = 0
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 1024
ksmps = 1
nchnls = 1
0dbfs = 1
gkChecks init 0

instr LagRange
  iTime = log(1000)/(log(2)*sr)
  kLag lag 2e38, iTime, -2e38
  kLagUD lagud 2e38, iTime, iTime, -2e38
  aInput init 2e38
  aLag lag aInput, iTime, -2e38
  kAudio downsamp aLag
  kStep timeinstk
  if kStep <= 2 then
    ; A pole of one half moves first to zero, then to 1e38.
    kExpected = kStep - 1
    if !(abs(kLag/1e38-kExpected) < .00001 && +         abs(kLagUD/1e38-kExpected) < .00001 && +         abs(kAudio/1e38-kExpected) < .00001) then
      printks "Lag span: expected %g, got %g/%g/%g\n", 0, +        kExpected*1e38, kLag, kLagUD, kAudio
      exitnowk -1
    endif
    gkChecks += 1
  endif
endin

instr FollowTail
  kStep timeinstk
  aInput = (kStep == 1 ? 1 : 0)
  ; One release update retains 1e-10 of the previous sample.
  iReleaseTime = log(1000)/(log(1e10)*sr)
  aEnvelope follow2 aInput, 1e-6, iReleaseTime
  kEnvelope downsamp aEnvelope
  if kStep == 2 then
    if !(abs(kEnvelope/1e-10-1) < .00001) then
      printks "Follow2 short tail: expected 1e-10, got %g\n", 0, kEnvelope
      exitnowk -1
    endif
    gkChecks += 1
  endif
endin

instr CheckCompletion
  if i(gkChecks) != 3 then
    exitnow -1
  endif
endin
</CsInstruments>
<CsScore>
i "LagRange" 0 .01
i "FollowTail" 0 .01
i "CheckCompletion" .02 .001
e
</CsScore>
</CsoundSynthesizer>
