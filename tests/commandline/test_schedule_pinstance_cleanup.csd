<CsTest>
description = "freeinactive() must not leave pending pinstance writes or stale Instr handles"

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

instr 9
  freeinactive()
endin

instr 10
  prints "children = %d, stale active = %d\n", giChildren, i(gkStaleActive)
  if giChildren != 2 || i(gkStaleActive) != 0 then
    prints("FAIL pinstance cleanup\n")
    exitnow(-1)
  endif
  prints("pass pinstance cleanup\n")
endin
</CsInstruments>
<CsScore>
i1 0 .05
i3 0 .50
i9 .10 0
i9 .15 0
i10 .30 0
e
</CsScore>
</CsoundSynthesizer>
