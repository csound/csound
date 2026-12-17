<CsTest>
description = "swtvoc current moving and exponential RMS windows stay finite and differ"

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
gkMod init 0.1
gkChecks init 0
gkMovingDiff init 0
gkExpDiff init 0

instr 1
  kCycle init 0
  kCycle += 1
  if kCycle < 6 then
    gkMod = 0.1
  else
    gkMod = 0.4
  endif
  aCar = 0.5
  aMod = gkMod
  wCar:swt swtanal aCar, 32, 32, 1, 2, 4, 0, 0, 1
  wMod:swt swtanal aMod, 32, 32, 1, 2, 4, 0, 0, 1
  wCur:swt swtvoc wCar, wMod, 0, 1, 0, 1, 0
  wMov:swt swtvoc wCar, wMod, 0, 1, 1, 4, 0
  wExp:swt swtvoc wCar, wMod, 0, 1, 2, 4, 0
  kCur:k[] swtget wCur, -1
  kMov:k[] swtget wMov, -1
  kExp:k[] swtget wExp, -1
  if kCycle >= 7 && kCycle <= 10 then
    kIndex = 0
    while kIndex < 64 do
      if kCur[kIndex] != kCur[kIndex] || abs(kCur[kIndex]) > 1000000 then
        printks "swtvoc current window produced a non-finite value: %g\n", 0, kCur[kIndex]
        exitnowk(-1)
      endif
      if kMov[kIndex] != kMov[kIndex] || abs(kMov[kIndex]) > 1000000 then
        printks "swtvoc moving window produced a non-finite value: %g\n", 0, kMov[kIndex]
        exitnowk(-1)
      endif
      if kExp[kIndex] != kExp[kIndex] || abs(kExp[kIndex]) > 1000000 then
        printks "swtvoc exponential window produced a non-finite value: %g\n", 0, kExp[kIndex]
        exitnowk(-1)
      endif
      kIndex += 1
    od
    if abs(kCur[0] - kMov[0]) > 0.000001 then
      gkMovingDiff += 1
    endif
    if abs(kCur[0] - kExp[0]) > 0.000001 then
      gkExpDiff += 1
    endif
    gkChecks += 1
  endif
endin

instr 9
  if i(gkChecks) != 4 then
    prints "swtvoc window checks did not complete: %d\n", i(gkChecks)
    exitnow(-1)
  endif
  if i(gkMovingDiff) == 0 then
    prints "swtvoc moving window matched the current frame window\n"
    exitnow(-1)
  endif
  if i(gkExpDiff) == 0 then
    prints "swtvoc exponential window matched the current frame window\n"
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
