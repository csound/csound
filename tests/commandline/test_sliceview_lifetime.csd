<CsTest>
description = "a sliceview keeps its source buffer alive after the source note ends"
[expect]
exit = 0
output = ["sliceview lifetime ok"]
output_excludes = ["FAILED", "PERF ERROR", "INIT ERROR"]
</CsTest>
<CsoundSynthesizer>
<CsInstruments>
sr = 44100
ksmps = 32
nchnls = 1
0dbfs = 1

instr 1
  kSource[] fillarray 10, 20, 30
  gkSlice[] sliceview kSource, 1, 2
endin

instr 2
  kLen lenarray gkSlice
  kIndex init 0
  if kLen == 2 && gkSlice[kIndex] == 20 then
    printks "sliceview lifetime ok\n", 0
  else
    printks "sliceview lifetime FAILED\n", 0
    exitnowk -1
  endif
  turnoff
endin
</CsInstruments>
<CsScore>
i 1 0 0.05
i 2 0.1 0.1
</CsScore>
</CsoundSynthesizer>
