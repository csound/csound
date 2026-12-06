<CsTest>
description = "dam preserves representable output when the gain or level ratio is below float range"
[expect]
exit = 0
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 48000
ksmps = 32
nchnls = 1
0dbfs = 1
gkChecked init 0
instr 1
  kPeriod init 0
  ; Fill the level window before raising the threshold.
  kThreshold = kPeriod < 32 ? 0 : 1e25
  aInput init 1e-25
  aOutput dam aInput, kThreshold, 1, 2, 0, 0
  kOutput downsamp aOutput
  if kPeriod == 33 then
    ; Level is input/sqrt(2); lower ratio 2 gives gain sqrt(threshold/level).
    ; With input*threshold = 1, the output must be the fourth root of 2.
    kExpected = pow(2, .25)
    if !(abs(kOutput-kExpected) < .000001) then
      printks "Expected finite output %g, got %g\n", 0, kExpected, kOutput
      exitnowk -1
    endif
    gkChecked += 1
  endif
  kPeriod += 1
endin
instr 2
  if i(gkChecked) != 3 then
    exitnow -1
  endif
endin

instr CheckQuietGain
  kPeriod init 0
  kThreshold = kPeriod < 32 ? 0 : (p4 == 0 ? 1e38 : 1e-37)
  iUpper = p4 == 0 ? 1 : 0
  aInput init 1e30
  aOutput dam aInput, kThreshold, iUpper, .125, 0, 0
  kOutput downsamp aOutput
  if kPeriod == 33 then
    ; These gains do not fit in binary32. Both output samples do fit.
    iExpected = p4 == 0 ? 8.838835e-28 : sqrt(2) * 1e-37
    if !(abs(kOutput / iExpected - 1) < .00002) then
      printks "Expected finite quiet output %g, got %g\n", 0, iExpected, kOutput
      exitnowk -1
    endif
    gkChecked += 1
  endif
  kPeriod += 1
endin
</CsInstruments>
<CsScore>
i 1 0 .03
i "CheckQuietGain" 0 .03 0
i "CheckQuietGain" 0 .03 1
i 2 .04 .01
e
</CsScore>
</CsoundSynthesizer>
