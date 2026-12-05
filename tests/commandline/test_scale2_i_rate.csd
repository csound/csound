<CsTest>
description = "i-rate scale2 maps and clamps inputs at initialization"

[expect]
exit = 0
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 1024
ksmps = 1
nchnls = 1
0dbfs = 1

instr 1
  iDefault scale2 p4, 10, 20
  iMinOnly scale2 p5, 0, 1, -1
  iReversed = scale2:i(p6, 8, 0, 2, 6)
  iLow scale2 -1, 10, 20
  iHigh scale2 2, 10, 20
  if !(iDefault == 15 && iMinOnly == .5 && iReversed == 6 && iLow == 10 && iHigh == 20) then
    prints "i-rate scale2 returned %g, %g, %g, %g, %g\n", iDefault, iMinOnly, iReversed, iLow, iHigh
    exitnow -1
  endif
endin
</CsInstruments>
<CsScore>
i 1 0 .01 .5 0 3
</CsScore>
</CsoundSynthesizer>
