<CsTest>
description = "Mode 0 stops the caller across a gap before its next opcode"
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0 -j2
</CsOptions>
<CsInstruments>
sr = 1000
ksmps = 10
nchnls = 1
0dbfs = 1

gkAfter init 0

instr 1
  if p4 == 1 then
    rCaller@global:Instr = this
    if times:k() >= 0.08 then
      turnoff2 1, 0, 0
      gkAfter = 1
    endif
  endif
endin

instr 2
  rGap@global:Instr = this
endin

instr Arrange
  iErr:i = splice(rGap, rCaller, 0)
  if iErr != 0 then
    exitnow(2)
  endif
endin

instr Check
  if active:i(1) != 0 || active:i(2) != 1 || i(gkAfter) != 0 then
    prints("Remaining notes %d, gap %d, ran after turnoff %d\n", active:i(1), active:i(2), i(gkAfter))
    exitnow(1)
  endif
endin
</CsInstruments>
<CsScore>
i 1 0 0.3 0
i 1 0.01 0.3 1
i 2 0.02 0.3
i "Arrange" 0.04 0
i "Check" 0.15 0
e
</CsScore>
</CsoundSynthesizer>
