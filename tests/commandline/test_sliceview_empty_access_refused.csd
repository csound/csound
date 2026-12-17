<CsTest>
description = "indexing a zero-length sliceview is refused instead of reading past the source"
[expect]
exit = "nonzero"
stderr = ["Array index 0 out of range"]
</CsTest>
<CsoundSynthesizer>
<CsInstruments>
sr = 44100
ksmps = 32
nchnls = 1

instr 1
  kSource[] fillarray 1, 2, 3
  ; start is one past the end, so this view has zero elements.
  kEmpty[] sliceview kSource, 3, 2
  kValue = kEmpty[0]
  printks "should not reach\n", 0
endin

</CsInstruments>
<CsScore>
i 1 0 0.1
</CsScore>
</CsoundSynthesizer>
