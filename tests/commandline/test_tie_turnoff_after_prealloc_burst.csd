<CsTest>
description = "tie, i -, and d turnoffs find held notes after prealloc burst and on play instances"
[expect]
exit = 0
output = ["prealloc burst tie and turnoff checks passed"]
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

prealloc 1, 512

giInits init 0
giTies init 0
giNoTieInits init 0
giTag[] init 40
gkLast[] init 40
gkNbLast init 0

instr 1
  iSlot = int((p1 - 1.0) * 100.0 + 0.5)
  giInits += 1
  if tival() == 1 then
    giTies += 1
  else
    giNoTieInits += 1
  endif
  if iSlot >= 1 && iSlot <= 32 then
    giTag[iSlot] = p4
  endif
  if iSlot >= 1 && iSlot <= 32 then
    gkLast[iSlot] = times:k()
  endif
endin

instr 2
  gkNbLast = times:k()
endin

instr PlayOne
  ref:InstrDef init 1
  rPlay@global:Instr = play(ref, 41)
endin

instr CheckTie
  if giInits != 34 || giTies != 1 || giNoTieInits != 33 then
    prints("after tie: inits=%d ties=%d notie=%d, expected 34, 1, 33\n", giInits, giTies, giNoTieInits)
    exitnow(1)
  endif
  if active:i(1) != 32 then
    prints("after tie active(1)=%d, expected 32\n", active:i(1))
    exitnow(1)
  endif
  if giTag[17] != 999 then
    prints("slot 17 tag=%d, expected 999\n", giTag[17])
    exitnow(1)
  endif
  if (isactive(rPlay) ? 1 : 0) == 0 then
    prints("play instance inactive after tie\n")
    exitnow(1)
  endif
endin

instr CheckBeforeTurnoff
  iSlot = 1
  while iSlot <= 32 do
    if i(gkLast, iSlot) < 0.07 then
      prints("before turnoff slot %d not playing (last=%g)\n", iSlot, i(gkLast, iSlot))
      exitnow(1)
    endif
    iSlot += 1
  od
  if i(gkNbLast) < 0.07 then
    prints("neighbor not playing before turnoff\n")
    exitnow(1)
  endif
endin

instr CheckTurnoffs
  iSlot = 1
  while iSlot <= 32 do
    if iSlot == 17 || iSlot == 23 then
      if i(gkLast, iSlot) > 0.115 then
        prints("slot %d still playing (last=%g)\n", iSlot, i(gkLast, iSlot))
        exitnow(1)
      endif
    else
      if i(gkLast, iSlot) < 0.125 then
        prints("slot %d stopped unexpectedly (last=%g)\n", iSlot, i(gkLast, iSlot))
        exitnow(1)
      endif
    endif
    iSlot += 1
  od
  if i(gkNbLast) < 0.125 then
    prints("neighbor stopped before its own turnoff\n")
    exitnow(1)
  endif
  if (isactive(rPlay) ? 1 : 0) != 0 then
    prints("play instance still active after i -1\n")
    exitnow(1)
  endif
endin

instr CheckFinal
  ; 32 score instances minus slots 17 and 23 = 30; the separate play instance
  ; was never counted in active(1) and its turnoff must not decrement it.
  if active:i(1) != 30 then
    prints("final active(1)=%d, expected 30\n", active:i(1))
    exitnow(1)
  endif
  if active:i(2) != 0 then
    prints("neighbor still active: %d\n", active:i(2))
    exitnow(1)
  endif
  if i(gkNbLast) > 0.27 then
    prints("neighbor stopped late (last=%g)\n", i(gkNbLast))
    exitnow(1)
  endif
  prints("prealloc burst tie and turnoff checks passed\n")
endin
</CsInstruments>
<CsScore>
i 1.01 0 -1 1
i 1.02 0 -1 2
i 1.03 0 -1 3
i 1.04 0 -1 4
i 1.05 0 -1 5
i 1.06 0 -1 6
i 1.07 0 -1 7
i 1.08 0 -1 8
i 1.09 0 -1 9
i 1.10 0 -1 10
i 1.11 0 -1 11
i 1.12 0 -1 12
i 1.13 0 -1 13
i 1.14 0 -1 14
i 1.15 0 -1 15
i 1.16 0 -1 16
i 1.17 0 -1 17
i 1.18 0 -1 18
i 1.19 0 -1 19
i 1.20 0 -1 20
i 1.21 0 -1 21
i 1.22 0 -1 22
i 1.23 0 -1 23
i 1.24 0 -1 24
i 1.25 0 -1 25
i 1.26 0 -1 26
i 1.27 0 -1 27
i 1.28 0 -1 28
i 1.29 0 -1 29
i 1.30 0 -1 30
i 1.31 0 -1 31
i 1.32 0 -1 32
i 2 0 -1
i "PlayOne" 0.02 1
i 1.17 0.05 -1 999
i "CheckTie" 0.07 0
i -1.17 0.1 0
d 1.23 0.1 0
i -1 0.1 0
i "CheckBeforeTurnoff" 0.085 0
i "CheckTurnoffs" 0.15 0
i -2 0.25 0
i "CheckFinal" 0.35 0
e 0.3
</CsScore>
</CsoundSynthesizer>
