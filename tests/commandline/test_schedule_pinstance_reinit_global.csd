<CsTest>
description = "pending schedule handles survive unrelated reinit and global destinations"

[expect]
exit = 0
output = ["pass schedule pinstance reinit global"]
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
gkGlobalLost init 0
gkReinitLost init 0
gkSupersededLost init 0
giChildren init 0
giFirst init 0
giSecond init 0

instr 1
  gChild@global:Instr = schedule(2, .20, .05)
endin

instr 2
  giChildren += 1
  if p4 == 1 then
    giFirst += 1
  elseif p4 == 2 then
    giSecond += 1
  endif
endin

instr 3
  child:Instr = schedule(2, .30, .05)
  reinit RE
  kEnv linseg 0, .1, 1, .1, 0
  goto END
RE:
  kEnv = 0.5
  rireturn
END:
  if timeinsts() > .31 && timeinsts() < .34 then
    playing:B = isactive(child)
    if !playing then
      gkReinitLost += 1
    endif
  endif
endin

instr 4
  if timeinsts() > .21 && timeinsts() < .24 then
    playing:B = isactive(gChild@global)
    if !playing then
      gkGlobalLost += 1
    endif
  endif
endin

instr 5
  child:Instr = schedule(2, .20, .05, 1)
  child:Instr = schedule(2, .10, .20, 2)
  if timeinsts() > .26 && timeinsts() < .28 then
    playing:B = isactive(child)
    if !playing then
      gkSupersededLost += 1
    endif
  endif
endin

instr 9
  prints "children = %d, global lost = %d, reinit lost = %d, superseded lost = %d\n", giChildren, i(gkGlobalLost), i(gkReinitLost), i(gkSupersededLost)
  if giChildren != 4 || giFirst != 1 || giSecond != 1 || i(gkGlobalLost) != 0 || i(gkReinitLost) != 0 || i(gkSupersededLost) != 0 then
    prints("FAIL schedule pinstance reinit global\n")
    exitnow(-1)
  endif
  prints("pass schedule pinstance reinit global\n")
endin
</CsInstruments>
<CsScore>
i1 0 .05
i4 0 .40
i3 0 .50
i5 0 .40
i9 .50 0
e
</CsScore>
</CsoundSynthesizer>
