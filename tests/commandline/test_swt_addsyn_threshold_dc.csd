<CsTest>
description = "swtaddsyn emits silence instead of DC for bands below kthresh"

[expect]
exit = 0
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0 --sample-accurate
</CsOptions>
<CsInstruments>
sr = 44100
ksmps = 32
nchnls = 1
0dbfs = 1
gkSilentMax init 0
gkSilentSum init 0
gkSilentCount init 0
gkActiveMax init 0
gkChecks init 0

instr 1
  aInput = 0.2 * oscili(1, 997)
  dcWave@global:swt swtanal aInput, 64, 64, 1, 2, 4, 0, 0, 1
endin

instr 2
  aOutput swtaddsyn dcWave, 1, 1, 0, 1, 1
  kCycle init 0
  kCycle += 1
  if kCycle >= 20 && kCycle <= 40 then
    kIndex = 0
    while kIndex < ksmps do
      kValue vaget kIndex, aOutput
      kAbs = abs(kValue)
      if kAbs > gkSilentMax then
        gkSilentMax = kAbs
      endif
      gkSilentSum += kValue
      gkSilentCount += 1
      kIndex += 1
    od
  endif
endin

instr 3
  aOutput swtaddsyn dcWave, 1, 1, 0, 0, 1
  kCycle init 0
  kCycle += 1
  if kCycle >= 20 && kCycle <= 40 then
    kIndex = 0
    while kIndex < ksmps do
      kValue vaget kIndex, aOutput
      kAbs = abs(kValue)
      if kAbs > gkActiveMax then
        gkActiveMax = kAbs
      endif
      kIndex += 1
    od
  endif
endin

instr 4
  kCycle init 0
  kCycle += 1
  if kCycle == 41 then
    if gkSilentCount == 0 then
      printks "swtaddsyn kthresh check had no silent samples\n", 0
      exitnowk(-1)
    endif
    if gkSilentMax > 0.000001 || abs(gkSilentSum / gkSilentCount) > 0.000001 then
      printks "swtaddsyn kthresh produced DC: max=%g mean=%g\n", 0, gkSilentMax, gkSilentSum / gkSilentCount
      exitnowk(-1)
    endif
    if gkActiveMax < 0.1 then
      printks "swtaddsyn kthresh=0 reference was silent: max=%g\n", 0, gkActiveMax
      exitnowk(-1)
    endif
    gkChecks += 1
  endif
endin

instr 5
  if i(gkChecks) != 1 then
    prints "swtaddsyn kthresh checks did not complete: %d\n", i(gkChecks)
    exitnow(-1)
  endif
endin
</CsInstruments>
<CsScore>
i 1 0 0.1
i 2 0 0.1
i 3 0 0.1
i 4 0 0.1
i 5 0.11 0.01
e
</CsScore>
</CsoundSynthesizer>
