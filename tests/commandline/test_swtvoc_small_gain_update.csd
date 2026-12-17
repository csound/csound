<CsTest>
description = "swtvoc smoothing retains gain updates below one binary32 ULP"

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
gkChecked init 0

instr 1
  aSilence = 0
  wIn:swt swtanal aSilence, 32, 32, 1, 2, 1, 0, 0, 1
  kCar:k[] init 64
  kMod:k[] init 64
  kCycle init 0
  kCycle += 1
  iTarget = 1 + 2 ^ (-20)
  kTarget = (kCycle < 20 ? 1 : iTarget)
  kIndex = 0
  while kIndex < 64 do
    kCar[kIndex] = 1
    kMod[kIndex] = kTarget
    kIndex += 1
  od

  wCar:swt swtset wIn, kCar, -1
  wMod:swt swtset wIn, kMod, -1
  wOut:swt swtvoc wCar, wMod, 0, 1, 0, 1, 0.99
  kOut:k[] swtget wOut, -1
  if kCycle == 580 then
    if !(abs(kOut[0] - iTarget) <= 2 ^ (-23)) then
      printks "swtvoc gain update stalled: output=%.9g target=%.9g\n", 0, kOut[0], iTarget
      exitnowk(-1)
    endif
    gkChecked = 1
  endif
endin

instr 9
  if i(gkChecked) != 1 then
    prints "swtvoc small gain check did not run\n"
    exitnow(-1)
  endif
endin
</CsInstruments>
<CsScore>
i 1 0 0.45
i 9 0.46 0.01
e
</CsScore>
</CsoundSynthesizer>
