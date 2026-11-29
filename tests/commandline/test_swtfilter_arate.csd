<CsTest>
description = "swtfilter a-rate controls vary gains within one SWT frame on the synthesis timeline"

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
gkInput[] init 96

instr 1
  aInput = 0.25
  wIn:swt swtanal aInput, 32, 32, 1, 2, 4, 0, 0, 1
  kInput:k[] swtget wIn, -1
  aMode = 2
  aBand = 2 * phasor(sr / ksmps)
  aSlope = 16
  wAll:swt swtfilter wIn, aMode, aBand, aSlope
  kAll:k[] swtget wAll, -1
  kMode init 2
  kSlope init 16
  wMixed:swt swtfilter wIn, kMode, aBand, kSlope
  kMixed:k[] swtget wMixed, -1
  kCycle init 0
  kCycle += 1
  if kCycle == 1 then
    kIndex = 0
    while kIndex < 96 do
      gkInput[kIndex] = kInput[kIndex]
      kIndex += 1
    od
  endif
  if kCycle == 2 then
    kBandIndex = 0
    while kBandIndex < 3 do
      kIndex = 0
      while kIndex < 32 do
        kBand = 2 * (kIndex / 32.0)
        kD = kBandIndex - kBand
        kGain = exp(-16 * kD * kD)
        kPos = kBandIndex * 32 + kIndex
        kWanted = gkInput[kPos] * kGain
        if abs(kAll[kPos] - kWanted) > 0.01 then
          printks "swtfilter.aaa per-sample gain failed: band=%d index=%d got=%g expected=%g\n", 0, kBandIndex, kIndex, kAll[kPos], kWanted
          exitnowk(-1)
        endif
        if abs(kMixed[kPos] - kWanted) > 0.01 then
          printks "swtfilter.kak per-sample gain failed: band=%d index=%d got=%g expected=%g\n", 0, kBandIndex, kIndex, kMixed[kPos], kWanted
          exitnowk(-1)
        endif
        if abs(kAll[kPos] - gkInput[kPos]) > 0.000001 then
          gkChecks += 1
        endif
        kIndex += 1
      od
      kBandIndex += 1
    od
  endif
endin

instr 9
  if i(gkChecks) < 1 then
    prints "swtfilter a-rate test did not observe per-sample modulation\n"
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
