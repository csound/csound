<CsTest>
description = "swtvoc clears skipped frames before a downstream vocoder and synth"

[expect]
exit = 0
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 32000
ksmps = 32
nchnls = 1
0dbfs = 1
gkDirectBad init 0
gkSecondBad init 0

instr 1
  kCar = (timeinsts() < 0.02 ? 0.5 : 0)
  aCar = kCar
  gwCar@global:swt swtanal aCar, 32, 32, 1, 2, 4, 0, 0, 1
endin

instr 2
  if timeinsts() < 0.02 || timeinsts() >= 0.05 then
    aMod = 0.25
    gwMod@global:swt swtanal aMod, 32, 32, 1, 2, 4, 0, 0, 1
  endif
endin

instr 3
  gwVoc1@global:swt swtvoc gwCar, gwMod, 0, 1, 0, 1, 0
  aDirect swtsynth gwVoc1
  kDirect downsamp aDirect
  if timeinsts() >= 0.05 then
    if timeinsts() < 0.052 then
      if kDirect > 0.001 then
        gkDirectBad = 1
      endif
      if kDirect < -0.001 then
        gkDirectBad = 1
      endif
    endif
  endif
endin

instr 4
  aCar2 = 0.5
  gwCar2@global:swt swtanal aCar2, 32, 32, 1, 2, 4, 0, 0, 1
  gwVoc2@global:swt swtvoc gwCar2, gwVoc1, 0, 1, 0, 1, 0
  aSecond swtsynth gwVoc2
  kSecond downsamp aSecond
  if timeinsts() >= 0.05 then
    if timeinsts() < 0.052 then
      if kSecond > 0.001 then
        gkSecondBad = 1
      endif
      if kSecond < -0.001 then
        gkSecondBad = 1
      endif
    endif
  endif
endin

instr 9
  if i(gkDirectBad) != 0 then
    prints "swtvoc direct synthesis replayed an old frame after the modulator pause\n"
    exitnow(-1)
  endif
  if i(gkSecondBad) != 0 then
    prints "downstream swtvoc replayed a skipped output frame after the modulator pause\n"
    exitnow(-1)
  endif
endin
</CsInstruments>
<CsScore>
i 1 0 0.1
i 2 0 0.1
i 3 0 0.1
i 4 0 0.1
i 9 0.11 0.01
e
</CsScore>
</CsoundSynthesizer>
