<CsTest>
description = "swtvoc resets internal state when a modulator stream restarts"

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
gkPostChecks init 0

instr 1
  aCar = 0.5
  gwCar@global:swt swtanal aCar, 32, 32, 1, 2, 4, 0, 0, 1
  aMod = p4
  gwMod@global:swt swtanal aMod, 32, 32, 1, 2, 4, 0, 0, 1
endin

instr 2
  aCarRef = 0.5
  aModRef = p4
  gwCarRef@global:swt swtanal aCarRef, 32, 32, 1, 2, 4, 0, 0, 1
  gwModRef@global:swt swtanal aModRef, 32, 32, 1, 2, 4, 0, 0, 1
  gwRefOut@global:swt swtvoc gwCarRef, gwModRef, 0, 1, 0, 1, 0
endin

instr 3
  gwOut@global:swt swtvoc gwCar, gwMod, 0, 1, 0, 1, 0
  kOut:k[] swtget gwOut, -1
  kRef:k[] swtget gwRefOut, -1
  if timeinsts() > 0.12 then
    kMaxErr = 0
    kEnergy = 0
    kIndex = 0
    while kIndex < 64 do
      if kOut[kIndex] != kOut[kIndex] || abs(kOut[kIndex]) > 1000000 then
        printks "swtvoc generation reset produced a non-finite value: %g\n", 0, kOut[kIndex]
        exitnowk(-1)
      endif
      kDiff = abs(kOut[kIndex] - kRef[kIndex])
      if kDiff > kMaxErr then
        kMaxErr = kDiff
      endif
      kEnergy += abs(kOut[kIndex])
      kIndex += 1
    od
    if kMaxErr > 0.001 then
      printks "swtvoc retained state after restart: %g\n", 0, kMaxErr
      exitnowk(-1)
    endif
    if kEnergy <= 0.000001 then
      printks "swtvoc produced no output after restart: %g\n", 0, kEnergy
      exitnowk(-1)
    endif
    gkPostChecks += 1
  endif
endin

instr 9
  if i(gkPostChecks) == 0 then
    prints "swtvoc generation reset checks did not complete\n"
    exitnow(-1)
  endif
endin
</CsInstruments>
<CsScore>
i 1 0 0.1 0.25
i 2 0 0.1 0
i 3 0 0.22
i 1 0.1 0.1 0.5
i 2 0.1 0.1 0.5
i 9 0.23 0.01
e
</CsScore>
</CsoundSynthesizer>
