<CsTest>
description = "swtfilter a-rate controls are captured per synthesis sample across overlapping SWT frames"

[expect]
exit = 0
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 44100
ksmps = 8
nchnls = 1
0dbfs = 1
gkChecks init 0
gkA0[] init 96
gkB0[] init 96
gkA1[] init 96
gkB1[] init 96

instr 1
  aInput = 0.25
  wIn:swt swtanal aInput, 32, 12, 1, 2, 4, 0, 1, 0
  aMode = 2
  aBand = 2 * phasor(sr / 32)
  aBandShift = 0.0625 + 2 * phasor(sr / 32)
  aSlope = 16
  wA:swt swtfilter wIn, aMode, aBand, aSlope
  wB:swt swtfilter wIn, aMode, aBandShift, aSlope
  kA:k[] swtget wA, -1
  kB:k[] swtget wB, -1
  kCycle init 0
  kCycle += 1
  if kCycle == 8 then
    kIndex = 0
    while kIndex < 96 do
      gkA0[kIndex] = kA[kIndex]
      gkB0[kIndex] = kB[kIndex]
      kIndex += 1
    od
  endif
  if kCycle == 10 then
    kIndex = 0
    while kIndex < 96 do
      gkA1[kIndex] = kA[kIndex]
      gkB1[kIndex] = kB[kIndex]
      kIndex += 1
    od
  endif
  if kCycle == 12 then
    kCheckSet = 0
    while kCheckSet < 2 do
      kPhaseStart = 0
      if kCheckSet == 1 then
        kPhaseStart = 12
      endif
      kBandIndex = 0
      while kBandIndex < 3 do
        kIndex = 0
        while kIndex < 32 do
          kPhase = kPhaseStart + kIndex
          if kPhase >= 32 then
            kPhase -= 32
          endif
          kBand = 2 * (kPhase / 32.0)
          kBandShift = 0.0625 + kBand
          kD1 = kBandIndex - kBand
          kD2 = kBandIndex - kBandShift
          kExpected = exp(-16 * kD1 * kD1) / exp(-16 * kD2 * kD2)
          kPos = kBandIndex * 32 + kIndex
          kValA = 0
          kValB = 0
          if kCheckSet == 0 then
            kValA = gkA0[kPos]
            kValB = gkB0[kPos]
          else
            kValA = gkA1[kPos]
            kValB = gkB1[kPos]
          endif
          if abs(kValB) > 0.000001 then
            if abs(kValA / kValB - kExpected) > 0.02 then
              printks "swtfilter overlapping a-rate capture failed: set=%d band=%d index=%d got=%g expected=%g\n", 0, kCheckSet, kBandIndex, kIndex, kValA / kValB, kExpected
              exitnowk(-1)
            endif
            if abs(kExpected - 1) > 0.05 then
              gkChecks += 1
            endif
          endif
          kIndex += 1
        od
        kBandIndex += 1
      od
      kCheckSet += 1
    od
  endif
endin

instr 9
  if i(gkChecks) < 2 then
    prints "swtfilter overlapping a-rate test did not observe per-sample modulation\n"
    exitnow(-1)
  endif
endin
</CsInstruments>
<CsScore>
i 1 0 0.01
i 9 0.02 0.01
e
</CsScore>
</CsoundSynthesizer>
