<CsTest>
description = "score tie, i - turnoff, and turnoff2 modes find instances on a non-contiguous actanchor chain"

[expect]
exit = 0
output = ["all actanchor turnoff checks passed"]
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

giTies init 0
giNoTieInits init 0

instr 1
  if tival() == 1 then
    giTies += 1
  else
    giNoTieInits += 1
  endif
  if p4 == 151 then
    rFrac@global:Instr = this
  endif
endin

instr 2
endin

instr PlayPA
  ref:InstrDef init 1
  rPA@global:Instr = play(ref)
endin

instr PlayPB
  ref:InstrDef init 1
  rPB@global:Instr = play(ref)
endin

instr PlayPC
  ref:InstrDef init 1
  rPC@global:Instr = play(ref)
endin

instr PlayPD
  ref:InstrDef init 1
  rPD@global:Instr = play(ref)
endin

instr PlayT2
  ref:InstrDef init 2
  rT2@global:Instr = play(ref)
endin

instr PlayT2B
  ref:InstrDef init 2
  rT2B@global:Instr = play(ref)
endin

; play appends to the end of actanchor regardless of insno. Reorder to get
; insno sequence [1(PA), 2(T2), 1(PB), 2(T2B), 1(PC)] before frac note.
instr Reorder
  i1:i = splice(rT2, rPB, 0)
  i2:i = splice(rT2B, rPC, 0)
  if i1 != 0 || i2 != 0 then
    prints("splice failed: %d %d\n", i1, i2)
    exitnow(1)
  endif
endin

opcode T2Once(pIns:k, pMode:k):void
  kOnce init 1
  if kOnce == 1 then
    turnoff2 pIns, pMode, 0
    kOnce = 0
  endif
endop

instr T2M4
  T2Once(1.5, 4)
endin

instr T2M1
  T2Once(1.0, 1)
endin

instr T2M2
  T2Once(1.0, 2)
endin

instr T2M0
  T2Once(1.0, 0)
endin

instr CheckBefore
  if (isactive(rPA) ? 1 : 0) == 0 || (isactive(rPB) ? 1 : 0) == 0 || (isactive(rPC) ? 1 : 0) == 0 then
    prints("a play instr 1 note is not active before tests\n")
    exitnow(1)
  endif
  if (isactive(rT2) ? 1 : 0) == 0 || (isactive(rT2B) ? 1 : 0) == 0 then
    prints("a play instr 2 note is not active before tests\n")
    exitnow(1)
  endif
endin

instr CheckTie
  if giTies != 1 || giNoTieInits != 4 then
    prints("after i 1: ties=%d notie=%d, expected 1, 4\n", giTies, giNoTieInits)
    exitnow(1)
  endif
  if (isactive(rPA) ? 1 : 0) == 0 || (isactive(rPB) ? 1 : 0) == 0 || (isactive(rPC) ? 1 : 0) == 0 then
    prints("tie deactivated a play instance\n")
    exitnow(1)
  endif
endin

instr CheckTurnoff1
  if (isactive(rPA) ? 1 : 0) != 0 then
    prints("i -1 did not turn off first held 1 on actanchor (rPA)\n")
    exitnow(1)
  endif
  if (isactive(rPB) ? 1 : 0) == 0 || (isactive(rPC) ? 1 : 0) == 0 || (isactive(rFrac) ? 1 : 0) == 0 then
    prints("i -1 turned off extra instr 1 instances\n")
    exitnow(1)
  endif
  if (isactive(rT2) ? 1 : 0) == 0 || (isactive(rT2B) ? 1 : 0) == 0 then
    prints("i -1 turned off instr 2 instances\n")
    exitnow(1)
  endif
endin

instr CheckMode4
  if (isactive(rFrac) ? 1 : 0) != 0 then
    prints("turnoff2 mode 4 did not turn off p1=1.5 note\n")
    exitnow(1)
  endif
  if (isactive(rPB) ? 1 : 0) == 0 || (isactive(rPC) ? 1 : 0) == 0 then
    prints("turnoff2 mode 4 turned off p1=1.0 notes\n")
    exitnow(1)
  endif
endin

instr CheckMode1
  if (isactive(rPB) ? 1 : 0) != 0 then
    prints("turnoff2 mode 1 did not turn off first match (rPB)\n")
    exitnow(1)
  endif
  if (isactive(rPC) ? 1 : 0) == 0 then
    prints("turnoff2 mode 1 turned off more than one instance\n")
    exitnow(1)
  endif
endin

instr CheckMode2
  if (isactive(rPD) ? 1 : 0) != 0 then
    prints("turnoff2 mode 2 did not turn off last match (rPD)\n")
    exitnow(1)
  endif
  if (isactive(rPC) ? 1 : 0) == 0 then
    prints("turnoff2 mode 2 turned off rPC instead of last match\n")
    exitnow(1)
  endif
endin

instr CheckMode0
  if (isactive(rPC) ? 1 : 0) != 0 then
    prints("turnoff2 mode 0 left rPC playing\n")
    exitnow(1)
  endif
  if (isactive(rT2) ? 1 : 0) == 0 || (isactive(rT2B) ? 1 : 0) == 0 then
    prints("turnoff2 mode 0 turned off instr 2 nodes\n")
    exitnow(1)
  endif
  prints("all actanchor turnoff checks passed\n")
endin
</CsInstruments>
<CsScore>
i "PlayPA" 0 1
i "PlayPB" 0 1
i "PlayPC" 0 1
i "PlayT2" 0 1
i "PlayT2B" 0 1
i "Reorder" 0.01 0
i 1.5 0.015 -1 151
i "CheckBefore" 0.03 0
i 1 0.05 -1 777
i "CheckTie" 0.07 0
i -1 0.1 0
i "CheckTurnoff1" 0.12 0
i "T2M4" 0.15 0.02
i "CheckMode4" 0.18 0
i "T2M1" 0.2 0.02
i "CheckMode1" 0.23 0
i "PlayPD" 0.24 1
i "T2M2" 0.26 0.02
i "CheckMode2" 0.29 0
i "T2M0" 0.32 0.02
i "CheckMode0" 0.35 0
e 0.4
</CsScore>
</CsoundSynthesizer>
