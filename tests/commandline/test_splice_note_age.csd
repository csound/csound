<CsTest>
description = "turnoff2 and maxalloc select by start order across a splice"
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

; Track performances by score slot because a replacement can reuse an address.
gkLast[] init 4
instr 1
  if p4 == 1 then
    rOld@global:Instr = this
  elseif p4 == 2 then
    rNew@global:Instr = this
  endif
  gkLast[p4] = times:k()
endin

instr Gap
  rGap@global:Instr = this
  gkLast[0] = times:k()
endin

instr Arrange
  maxalloc 1, 2, p5
  ; Put the gap before the newer note, or move the older note past the gap.
  if p4 == 1 then
    iErr:i = splice(rGap, rNew, 0)
  else
    iErr = splice(rOld, rGap, 1)
  endif
  if iErr != 0 then
    exitnow(2)
  endif
endin

instr Stop
  turnoff2 1, p4, 0
endin

instr Check
  ; p4 = stopped slot, p5 = expected count
  if active:i(1) != p5 || active:i("Gap") != 1 || i(gkLast, 0) < p2 - 0.02 || \
     i(gkLast, p4) > p2 - 0.04 || i(gkLast, 3-p4) < p2 - 0.02 || \
     (p5 == 2 && i(gkLast, 3) < p2 - 0.02) then
    prints("At %.2f expected slot %d stopped, active %d, last old/new/replacement %.2f %.2f %.2f\n", p2, p4, active:i(1), i(gkLast,1), i(gkLast,2), i(gkLast,3))
    exitnow(1)
  endif
endin
</CsInstruments>
<CsScore>
i "Gap" 0 1.2
; Old, gap, new. Mode 2 must search beyond the gap.
i 1 0 0.18 1
i 1 0.02 0.16 2
i "Arrange" 0.04 0 1 0
i "Stop" 0.06 0.01 2
i "Check" 0.12 0 2 1
; New, gap, old. Mode 1 must find the old note at the back.
i 1 0.20 0.18 1
i 1 0.22 0.16 2
i "Arrange" 0.24 0 0 0
i "Stop" 0.26 0.01 1
i "Check" 0.32 0 1 1
; Repeat both orders with a third note triggering maxalloc.
i 1 0.40 0.18 1
i 1 0.42 0.16 2
i "Arrange" 0.44 0 1 2
i 1 0.46 0.12 3
i "Check" 0.52 0 2 2
i 1 0.60 0.18 1
i 1 0.62 0.16 2
i "Arrange" 0.64 0 0 1
i 1 0.66 0.12 3
i "Check" 0.72 0 1 2
; With the newer note first, mode 2 must still stop it.
i 1 0.80 0.18 1
i 1 0.82 0.16 2
i "Arrange" 0.84 0 0 0
i "Stop" 0.86 0.01 2
i "Check" 0.92 0 2 1
i 1 1.00 0.18 1
i 1 1.02 0.16 2
i "Arrange" 1.04 0 0 2
i 1 1.06 0.12 3
i "Check" 1.12 0 2 2
e
</CsScore>
</CsoundSynthesizer>
