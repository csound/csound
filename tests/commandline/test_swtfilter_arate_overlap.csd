<CsTest>
description = "swtfilter a-rate controls are captured per synthesis sample with overlapping SWT frames"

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
gkA[] init 96
gkB[] init 96

instr 1
  aInput = 0.25
  wIn:swt swtanal aInput, 32, 8, 1, 2, 4, 0, 1, 0
  aMode = 2
  aBand = 2 * phasor(sr / ksmps)
  aBandShift = 0.0625 + 2 * phasor(sr / ksmps)
  aSlope = 16
  wA:swt swtfilter wIn, aMode, aBand, aSlope
  wB:swt swtfilter wIn, aMode, aBandShift, aSlope
  kA:k[] swtget wA, -1
  kB:k[] swtget wB, -1
  kCycle init 0
  kCycle += 1
  if kCycle == 2 then
    kIndex = 0
    while kIndex < 96 do
      gkA[kIndex] = kA[kIndex]
      gkB[kIndex] = kB[kIndex]
      kIndex += 1
    od
  endif
  if kCycle == 3 then
    kBandIndex = 0
    while kBandIndex < 3 do
      kIndex = 0
      while kIndex < 32 do
        kBand = 2 * (kIndex / 32.0)
        kBandShift = 0.0625 + kBand
        kD1 = kBandIndex - kBand
        kD2 = kBandIndex - kBandShift
        kExpected = exp(-16 * kD1 * kD1) / exp(-16 * kD2 * kD2)
        kPos = kBandIndex * 32 + kIndex
        if abs(gkB[kPos]) > 0.000001 then
          if abs(gkA[kPos] / gkB[kPos] - kExpected) > 0.02 then
            printks "swtfilter overlapping a-rate capture failed: band=%d index=%d got=%g expected=%g\n", 0, kBandIndex, kIndex, gkA[kPos] / gkB[kPos], kExpected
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
  endif
endin

instr 9
  if i(gkChecks) < 1 then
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
