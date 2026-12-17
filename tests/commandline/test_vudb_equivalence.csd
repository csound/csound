<CsTest>
description = "vudb matches resolved rms/dbamp/lagud chain within 1 dB"
[expect]
exit = 0
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0 --sample-accurate
</CsOptions>
<CsInstruments>
sr = 8000
ksmps = 16
nchnls = 1
0dbfs = 1
gkDefaultChecks init 0
gkChangingChecks init 0
gkExtremeChecks init 0
gkFailures init 0

instr DefaultCase
  aOsc oscili 0.5, 440
  if p4 == 0 then
    aSig = aOsc
  elseif p4 == 1 then
    aSig = 0
  else
    aSig = 0.25
  endif

  kRef = lagud(dbamp(rms(aSig) + 1e-12), 0.05, 0.5)
  kVudb = vudb(aSig)
  if !(abs(kVudb - kRef) <= 1.0) then
    printks "vudb default mismatch: ref=%.9g vudb=%.9g diff=%.9g\n", 0, \
      kRef, kVudb, abs(kVudb - kRef)
    gkFailures += 1
    exitnowk(-1)
  endif
  gkDefaultChecks += 1
endin

instr ChangingCase
  kCycle init 0
  kCycle += 1
  kUpIn init 0
  kDownIn init 0

  ; Exercise -1 sentinels, explicit zero substitutions, and changing times.
  if kCycle % 6 == 1 then
    kUpIn = -1
    kDownIn = -1
  elseif kCycle % 6 == 2 then
    kUpIn = 0.1
    kDownIn = -1
  elseif kCycle % 6 == 3 then
    kUpIn = -1
    kDownIn = 0.4
  elseif kCycle % 6 == 4 then
    kUpIn = 0
    kDownIn = 0.3
  elseif kCycle % 6 == 5 then
    kUpIn = 0.2
    kDownIn = 0
  else
    kUpIn = 0
    kDownIn = 0
  endif

  ; Resolve the lag times in the test independently of vudb.
  kKup = kUpIn
  kKdown = kDownIn
  if kKup >= 0 then
    if kKdown < 0 then
      kKdown = kKup * 10
    endif
  else
    if kKdown < 0 then
      kKup = 0.05
      kKdown = kKup * 10
    else
      kKup = kKdown / 10
    endif
  endif
  if kKup == 0 then
    kKup = 0.01
  endif
  if kKdown == 0 then
    kKdown = kKup * 10
  endif

  aSig oscili 0.4, 333
  kRef = lagud(dbamp(rms(aSig) + 1e-12), kKup, kKdown)
  kVudb = vudb(aSig, kUpIn, kDownIn)
  if !(abs(kVudb - kRef) <= 1.0) then
    printks "vudb changing-lag mismatch: up=%g down=%g ref=%.9g vudb=%.9g diff=%.9g\n", \
      0, kUpIn, kDownIn, kRef, kVudb, abs(kVudb - kRef)
    gkFailures += 1
    exitnowk(-1)
  endif
  gkChangingChecks += 1
endin

instr ExtremeCase
  iFloat = (16777217 == 16777216 ? 1 : 0)
  ; Trigger the full RMS fallback in double builds while staying finite in float builds.
  iExtreme = (iFloat == 1 ? 1e30 : 1e120)
  kCycle init 0
  kCycle += 1
  aOsc oscili 0.4, 250
  aSig = aOsc
  if kCycle <= 4 then
    aSig = iExtreme
  endif

  kRef = lagud(dbamp(rms(aSig) + 1e-12), 0.05, 0.5)
  kVudb = vudb(aSig)
  if !(abs(kVudb - kRef) <= 1.0) then
    printks "vudb extreme-input mismatch on cycle %d: ref=%.9g vudb=%.9g diff=%.9g\n", \
      0, kCycle, kRef, kVudb, abs(kVudb - kRef)
    gkFailures += 1
    exitnowk(-1)
  endif
  gkExtremeChecks += 1
endin

instr Done
  if i(gkFailures) != 0 || i(gkDefaultChecks) < 8 || \
     i(gkChangingChecks) < 12 || i(gkExtremeChecks) < 50 then
    prints "vudb checks incomplete: default=%d changing=%d extreme=%d failures=%d\n", \
      i(gkDefaultChecks), i(gkChangingChecks), i(gkExtremeChecks), i(gkFailures)
    exitnow(-1)
  endif
endin
</CsInstruments>
<CsScore>
; Final partial blocks with active tails of 1, 2, and 3 samples.
i "DefaultCase" 0 [17/8000] 0
i "DefaultCase" 0 [18/8000] 0
i "DefaultCase" 0 [19/8000] 0
; Partial starting blocks at sample offsets 1, 2, and 3.
i "DefaultCase" [1/8000] [32/8000] 1
i "DefaultCase" [2/8000] [33/8000] 0
i "DefaultCase" [3/8000] [34/8000] 2
i "ChangingCase" [5/8000] [.024]
i "ExtremeCase" [3/8000] [.12]
i "Done" .15 .001
e
</CsScore>
</CsoundSynthesizer>
