<CsTest>
description = "Score ties and turnoffs leave a play instance under its owner's control"
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 1000
ksmps = 10
nchnls = 1
0dbfs = 1

gkLast init 0
giTies init 0

instr 1
  if tival() == 1 then
    giTies += 1
  endif
  if p4 == 1 then
    gkLast = times:k()
  endif
endin

instr Owner
  ref:InstrDef init 1
  note:Instr = play(ref, 1)
  turnoff note, times:k() >= 0.20 ? 1 : 0
endin

; play runs outside the score instance count. Check its performance separately.
instr Check
  if active:i(1) != p4 || giTies != p5 || i(gkLast) < p2 - 0.011 then
    prints("At %.2f active %d, ties %d, last play %.2f, expected %d, %d and still playing\n", p2, active:i(1), giTies, i(gkLast), p4, p5)
    exitnow(1)
  endif
endin

instr CheckStopped
  if abs(i(gkLast) - 0.20) > 0.011 then
    prints("Last play %.2f, expected stop at 0.20\n", i(gkLast))
    exitnow(1)
  endif
endin
</CsInstruments>
<CsScore>
i "Owner" 0 0.30
i -1 0.02 0
i "Check" 0.04 0 0 0
i 1 0.05 -1 0
i "Check" 0.07 0 1 0
i 1 0.08 0.03 0
i "Check" 0.09 0 1 1
i "Check" 0.13 0 0 1
i 1 0.14 -1 0
d 1 0.16 0
i "Check" 0.18 0 0 1
i "CheckStopped" 0.26 0
e
</CsScore>
</CsoundSynthesizer>
