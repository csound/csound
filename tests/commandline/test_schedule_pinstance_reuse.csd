<CsTest>
description = "delayed schedule() must not overwrite a reused parent's Instr handle and must deliver to a live parent"

[expect]
exit = 0
output = ["pass schedule pinstance"]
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
gkLost init 0
gkLiveLost init 0
giChildren init 0

instr 1
  child:Instr = schedule(2, p4, p6, p5)
  if p5 == 2 && timeinsts() > .20 && timeinsts() < .24 then
    playing:B = isactive(child)
    if !playing then
      gkLost += 1
    endif
  endif
  if p5 == 3 && timeinsts() > .21 && timeinsts() < .24 then
    playing:B = isactive(child)
    if !playing then
      gkLiveLost += 1
    endif
  endif
endin

instr 2
  giChildren += 1
endin

instr 9
  prints "delayed children = %d, lost = %d, live lost = %d\n", giChildren, i(gkLost), i(gkLiveLost)
  if giChildren != 3 || i(gkLost) != 0 || i(gkLiveLost) != 0 then
    prints("FAIL schedule pinstance\n")
    exitnow(-1)
  endif
  prints("pass schedule pinstance\n")
endin
</CsInstruments>
<CsScore>
i1 0 .05 .20 1 .05
i1 .10 .35 0 2 .40
i1 0 .50 .20 3 .05
i9 .52 0
e
</CsScore>
</CsoundSynthesizer>
