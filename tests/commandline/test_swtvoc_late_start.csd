<CsTest>
description = "swtvoc waits for a silent modulator before producing nonzero output"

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
gkEarlyZero init 0
gkLateEnergy init 0

instr 1
  aCar = 0.5
  gwCar@global:swt swtanal aCar, 32, 32, 1, 2, 4, 0, 0, 1
  kGate init 0
  if timeinsts() > 0.08 then
    kGate = 1
  endif
  aMod = 0.5 * kGate
  gwMod@global:swt swtanal aMod, 32, 32, 1, 2, 4, 0, 0, 1
endin

instr 2
  gwOut@global:swt swtvoc gwCar, gwMod, 0, 1, 0, 1, 0
  kOut:k[] swtget gwOut, -1
  kCycle init 0
  kCycle += 1
  if kCycle >= 3 && timeinsts() <= 0.07 then
    kEnergy = 0
    kIndex = 0
    while kIndex < 64 do
      kEnergy += abs(kOut[kIndex])
      if kOut[kIndex] != kOut[kIndex] then
        printks "swtvoc late start produced a non-finite value: %g\n", 0, kOut[kIndex]
        exitnowk(-1)
      endif
      kIndex += 1
    od
    if kEnergy > 0.001 then
      printks "swtvoc produced output before the modulator started: %g\n", 0, kEnergy
      exitnowk(-1)
    endif
  endif
  if kCycle < 100 then
    gkEarlyZero += 1
  endif
  if kCycle >= 120 && kCycle <= 150 then
    kEnergy = 0
    kIndex = 0
    while kIndex < 64 do
      kEnergy += abs(kOut[kIndex])
      kIndex += 1
    od
    if kEnergy > 0.000001 then
      gkLateEnergy += 1
    endif
  endif
endin

instr 9
  if i(gkEarlyZero) == 0 then
    prints "swtvoc late-start early checks did not complete\n"
    exitnow(-1)
  endif
  if i(gkLateEnergy) == 0 then
    prints "swtvoc late-start modulator never produced output\n"
    exitnow(-1)
  endif
endin
</CsInstruments>
<CsScore>
i 1 0 0.2
i 2 0 0.2
i 9 0.21 0.01
e
</CsScore>
</CsoundSynthesizer>
