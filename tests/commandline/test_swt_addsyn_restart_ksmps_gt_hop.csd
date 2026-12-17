<CsTest>
description = "swtaddsyn consumes pending SWT frames immediately after a same-layout stream restart when ksmps exceeds hop size"

[expect]
exit = 0
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0 --sample-accurate
</CsOptions>
<CsInstruments>
sr = 44100
ksmps = 128
nchnls = 1
0dbfs = 1
gkActive init 0
gkCrossings init 0
gkPrev init 0

instr 1
  aInput = 0.2 * oscili(1, p4)
  restartWave@global:swt swtanal aInput, 64, 64, 1, 2, 4, 0, 0, 1
endin

instr 2
  aOutput swtaddsyn restartWave, 1, 1, 0, 0, 1
  kCycle init 0
  kCycle += 1
  kActive = 0
  kCrossings = 0
  kIndex = 0
  while kIndex < ksmps do
    kValue vaget kIndex, aOutput
    if kCycle == 29 && kIndex >= 64 then
      if abs(kValue) > 0.001 then
        kActive += 1
      endif
    endif
    if kCycle >= 30 && kCycle <= 34 then
      if gkPrev <= 0 && kValue > 0 then
        kCrossings += 1
      endif
    endif
    gkPrev = kValue
    kIndex += 1
  od
  if kCycle == 29 then
    gkActive = kActive
  endif
  gkCrossings += kCrossings
endin

instr 3
  if i(gkActive) < 20 || i(gkCrossings) < 17 || i(gkCrossings) > 25 then
    prints "swtaddsyn restart checks failed: active=%d crossings=%d\n", i(gkActive), i(gkCrossings)
    exitnow(-1)
  endif
endin
</CsInstruments>
<CsScore>
i 1 0 0.05 997
i 1 0.08126870748 0.2 1499
i 2 0 0.25
i 3 0.26 0.01
e
</CsScore>
</CsoundSynthesizer>
