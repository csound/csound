<CsTest>
description = "freeinactive() must not leave pending pinstance writes or stale Instr handles; turnoff(handle) must flush files"

[expect]
exit = 0
output = ["pass pinstance cleanup"]
output_excludes = ["FAIL"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr=1000
ksmps=10
nchnls=1
0dbfs=1
giChildren init 0
gkStaleActive init 0
giTurnoffFlushed init 0

instr 1
  child:Instr = schedule(2, .20, .05)
endin

instr 2
  giChildren += 1
endin

instr 3
  child:Instr = schedule(2, .01, .05)
  if timeinsts() > .16 && timeinsts() < .19 then
    playing:B = isactive(child)
    if playing then
      gkStaleActive += 1
    endif
    delete(child)
  endif
endin

instr 4
  child:Instr = schedule(5, 0, 10)
  kTrig init 0
  if timeinsts() > .10 && timeinsts() < .12 then
    kTrig = 1
  endif
  turnoff(child, kTrig)
endin

instr 5
  kCycle timeinstk
  dumpk kCycle + 100, "pinstance_turnoff.dat", 7, 0
endin

instr 6
  kVal readk "pinstance_turnoff.dat", 7, 0.01
  if kVal >= 101 then
    giTurnoffFlushed = 1
    turnoff
  endif
endin

instr 9
  freeinactive()
endin

instr 10
  prints "children = %d, stale active = %d, turnoff flushed = %d\n", giChildren, i(gkStaleActive), giTurnoffFlushed
  if giChildren != 2 || i(gkStaleActive) != 0 || giTurnoffFlushed != 1 then
    prints("FAIL pinstance cleanup\n")
    exitnow(-1)
  endif
  prints("pass pinstance cleanup\n")
endin
</CsInstruments>
<CsScore>
i1 0 .05
i3 0 .50
i4 0 .30
i6 .15 0
i9 .10 0
i9 .15 0
i10 .30 0
e
</CsScore>
</CsoundSynthesizer>
