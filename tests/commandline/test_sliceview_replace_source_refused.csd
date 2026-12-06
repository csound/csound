<CsTest>
description = "sliceview refuses to replace a source that still has live slices"
[expect]
exit = "nonzero"
stderr = ["sliceview: could not create shared slice"]
</CsTest>
<CsoundSynthesizer>
<CsInstruments>
sr = 44100
ksmps = 32
nchnls = 1

instr 1
  kSource[] fillarray 10, 20, 30, 40
  kView[] sliceview kSource, 1, 2
  kOther[] fillarray 1, 2
  ; kSource still backs kView, so it cannot become a view of kOther.
  kSource[] sliceview kOther, 0, 1
  printks "should not reach\n", 0
endin

</CsInstruments>
<CsScore>
i 1 0 0.1
</CsScore>
</CsoundSynthesizer>
