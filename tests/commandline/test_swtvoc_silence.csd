<CsTest>
description = "swtvoc keeps silent inputs finite and silent"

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
  aCar = 0
  aMod = 0
  wCar:swt swtanal aCar, 32, 32, 1, 2, 4, 0, 0, 1
  wMod:swt swtanal aMod, 32, 32, 1, 2, 4, 0, 0, 1
  wOut:swt swtvoc wCar, wMod, 0, 1, 0, 1, 0
  kOut:k[] swtget wOut, -1
  kCycle init 0
  kCycle += 1
  if kCycle >= 3 && kCycle <= 8 then
    kIndex = 0
    while kIndex < 64 do
      if kOut[kIndex] != kOut[kIndex] || abs(kOut[kIndex]) > 0.000001 then
        printks "swtvoc silence check failed: cycle=%d index=%d value=%g\n", 0, kCycle, kIndex, kOut[kIndex]
        exitnowk(-1)
      endif
      kIndex += 1
    od
    gkChecks += 1
  endif
endin

instr 9
  if i(gkChecks) != 6 then
    prints "swtvoc silence checks did not complete: %d\n", i(gkChecks)
    exitnow(-1)
  endif
endin
</CsInstruments>
<CsScore>
i 1 0 0.02
i 9 0.03 0.01
e
</CsScore>
</CsoundSynthesizer>
