<CsTest>
description = "swtvoc smoothing lags a modulator step while zero smoothing tracks immediately"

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
gkLagChecks init 0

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
  wRaw:swt swtvoc wCar, wMod, 0, 1, 0, 1, 0
  wSmooth:swt swtvoc wCar, wMod, 0, 1, 0, 1, 0.9
  kCar:k[] swtget wCar, 0
  kRaw:k[] swtget wRaw, 0
  kSmooth:k[] swtget wSmooth, 0
  if kCycle >= 7 && kCycle <= 9 then
    if abs(kCar[0]) > 0.000001 then
      kRawGain = kRaw[0] / kCar[0]
      kSmoothGain = kSmooth[0] / kCar[0]
      if kSmoothGain >= kRawGain then
        printks "swtvoc smoothing did not lag the step: raw=%g smooth=%g\n", 0, kRawGain, kSmoothGain
        exitnowk(-1)
      endif
      gkLagChecks += 1
    endif
  endif
endin

instr 9
  if i(gkLagChecks) == 0 then
    prints "swtvoc smoothing checks did not complete\n"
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
