<CsTest>
description = "reshapearray refuses to replace shape metadata of a source with live slices"
[expect]
exit = "nonzero"
stderr = ["reshapearray: cannot reshape an array while shared views are live"]
</CsTest>
<CsoundSynthesizer>
<CsInstruments>
sr = 44100
ksmps = 32
nchnls = 1

instr 1
  kSource[] fillarray 1, 2, 3, 4
  kView[] sliceview kSource, 0, 1
  ; Changing the dimension count would reallocate the sidecar's size metadata.
  reshapearray kSource, 2, 2
  printks "should not reach\n", 0
endin

</CsInstruments>
<CsScore>
i 1 0 0.1
</CsScore>
</CsoundSynthesizer>
