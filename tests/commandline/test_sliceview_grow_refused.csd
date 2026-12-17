<CsTest>
description = "sliceview cannot be grown by writing past its length"
[expect]
exit = "nonzero"
stderr = ["Cannot grow an array that is shared with a slice"]
</CsTest>
<CsoundSynthesizer>
<CsInstruments>
sr = 44100
ksmps = 32
nchnls = 1

instr 1
  kSource[] fillarray 10, 20, 30, 40
  kSlice[] sliceview kSource, 1, 2
  kSlice[3] = 5
  printks "should not reach\n", 0
endin
</CsInstruments>
<CsScore>
i 1 0 0.1
</CsScore>
</CsoundSynthesizer>
