<CsTest>
description = "swtfilter k-rate modes apply the expected gains and clamp controls"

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
  aInput = 0.25
  wIn:swt swtanal aInput, 32, 32, 1, 2, 4, 0, 0, 1
  kInput:k[] swtget wIn, -1
  kMode init p4
  kCentre init p5
  kSlope init p6
  kWantedMode init p4
  kWantedCentre init p5
  kWantedSlope init p6
  if kWantedMode < 0 || kWantedMode > 3 then
    kWantedMode = 0
  endif
  if kWantedCentre < 0 then
    kWantedCentre = 0
  elseif kWantedCentre > 2 then
    kWantedCentre = 2
  endif
  if kWantedSlope < 0.01 then
    kWantedSlope = 0.01
  elseif kWantedSlope > 64 then
    kWantedSlope = 64
  endif
  wFiltered:swt swtfilter wIn, kMode, kCentre, kSlope
  kOutput:k[] swtget wFiltered, -1
  kCycle init 0
  kCycle += 1
  if kCycle >= 2 && kCycle <= 6 then
    kBand = 0
    while kBand < 3 do
      kD = kBand - kWantedCentre
      kGain = 0
      if kWantedMode == 0 then
        kX = kWantedSlope * kD
        if kX > 60 then
          kX = 60
        elseif kX < -60 then
          kX = -60
        endif
        kSig = 1 / (1 + exp(-kX))
        kGain = 1 - kSig
      elseif kWantedMode == 1 then
        kX = kWantedSlope * kD
        if kX > 60 then
          kX = 60
        elseif kX < -60 then
          kX = -60
        endif
        kGain = 1 / (1 + exp(-kX))
      elseif kWantedMode == 2 then
        kGain = exp(-kWantedSlope * kD * kD)
      else
        kGain = 1 - exp(-kWantedSlope * kD * kD)
      endif
      kIndex = 0
      while kIndex < 32 do
        kPos = kBand * 32 + kIndex
        kWanted = kInput[kPos] * kGain
        if abs(kOutput[kPos] - kWanted) > 0.00001 then
          printks "swtfilter mode failed: cycle=%d pos=%d got=%g expected=%g\n", 0, kCycle, kPos, kOutput[kPos], kWanted
          exitnowk(-1)
        endif
        kIndex += 1
      od
      kBand += 1
    od
    gkChecks += 1
  endif
endin

instr 9
  if i(gkChecks) != 30 then
    prints "swtfilter mode checks did not complete: %d\n", i(gkChecks)
    exitnow(-1)
  endif
endin
</CsInstruments>
<CsScore>
i 1 0 0.02 0 0 1
i 1 0.03 0.02 1 0 1
i 1 0.06 0.02 2 1 1
i 1 0.09 0.02 3 1 1
i 1 0.12 0.02 99 -5 0
i 1 0.15 0.01 1e30 1 1
i 9 0.17 0.01
e
</CsScore>
</CsoundSynthesizer>
