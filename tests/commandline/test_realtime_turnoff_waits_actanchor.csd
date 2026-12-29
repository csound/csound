<CsTest>
description = "under --realtime, turnoff waits use actanchor for a non-contiguous play chain and prealloc pool"
args = ["-d", "-odac", "-+rtaudio=null", "--realtime"]

[expect]
exit = 0
output = ["turnoff used actanchor active state"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-m128 -b 10 -B 20
</CsOptions>
<CsInstruments>
sr = 1000
ksmps = 10
nchnls = 1
0dbfs = 1

prealloc 1, 512

gkNow init 0
gkLast[] init 50

instr Clock
  gkNow = times:k()
endin

; play appends at the end of actanchor in call order with p1 = insno and
; offtim < 0. These five calls leave PA, PB and PC in insno order
; 1, 2, 1, 3, 1 on actanchor. They are not on instr 1's tp->instance list.
instr PlayPA
  ref:InstrDef init 1
  rPA@global:Instr = play(ref, 41)
endin

instr PlayT2
  ref:InstrDef init 2
  rT2@global:Instr = play(ref)
endin

instr PlayPB
  ref:InstrDef init 1
  rPB@global:Instr = play(ref, 42)
endin

instr PlayT3
  ref:InstrDef init 3
  rT3@global:Instr = play(ref)
endin

instr PlayPC
  ref:InstrDef init 1
  rPC@global:Instr = play(ref, 43)
endin

opcode Spin(seconds:i):void
  iStart = i(gkNow)
  iSpin = 0
  while i(gkNow) < iStart + seconds && iSpin < 1e9 do
    iSpin += 1
  od
endop

instr 1
  gkLast[p4] = times:k()
  if p5 != 0 then
    Spin(p5)
  endif
endin

instr 2
endin

instr 3
endin

instr Check
  ; PA (slot 41) performs up to the i -1 at 0.101, not until 0.3.
  iLastPA = i(gkLast, 41)
  if iLastPA < 0.09 then
    prints("PA stopped before its turnoff (last=%g)\n", iLastPA)
    exitnow(1)
  endif
  if iLastPA > 0.2 then
    prints("turnoff of p1 = 1 wrongly waited until %g\n", iLastPA)
    exitnow(1)
  endif
  if (isactive(rPA) ? 1 : 0) != 0 then
    prints("PA is still active\n")
    exitnow(1)
  endif
  if (isactive(rPB) ? 1 : 0) == 0 || (isactive(rPC) ? 1 : 0) == 0 || i(gkLast, 42) < 0.4 || i(gkLast, 43) < 0.4 then
    prints("i -1 turned off more than one p1 = 1 instance\n")
    exitnow(1)
  endif
  if (isactive(rT2) ? 1 : 0) == 0 || (isactive(rT3) ? 1 : 0) == 0 then
    prints("instr 2 or 3 play instance was turned off\n")
    exitnow(1)
  endif
  if i(gkLast, 44) < 0.4 then
    prints("held p1 = 1.2 note stopped performing (last=%g)\n", i(gkLast, 44))
    exitnow(1)
  endif
  prints("turnoff used actanchor active state\n")
  scoreline_i("e")
endin
</CsInstruments>
<CsScore>
i "Clock" 0 -1
i "PlayPA" 0 1
i "PlayT2" 0 1
i "PlayPB" 0 1
i "PlayT3" 0 1
i "PlayPC" 0 1
i 1.2 0 -1 44
i 1.5 0.1 -1 45 0.2
i -1 0.101 0
i "Check" 0.45 0
e 5
</CsScore>
</CsoundSynthesizer>
