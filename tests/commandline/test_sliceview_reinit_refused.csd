<CsTest>
description = "sliceview refuses to reinitialize a source with live slices"
[expect]
exit = "nonzero"
stderr = ["cannot reinitialize an array while shared slices refer to it"]
</CsTest>
<CsoundSynthesizer>
<CsInstruments>
sr = 44100
ksmps = 32
nchnls = 1

instr 1
  kSource[] fillarray 10, 20, 30, 40
  kSlice[] sliceview kSource, 1, 2
  kSource[] init 8
  printks "should not reach\n", 0
endin
</CsInstruments>
<CsScore>
i 1 0 0.1
</CsScore>
</CsoundSynthesizer>
