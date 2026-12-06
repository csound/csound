<CsTest>
description = "k-rate slicearray rejects a long string before allocating at performance"
[expect]
exit = "nonzero"
stderr = ["slicearray: destination string buffer too small"]
output = ["Output unchanged"]
output_excludes = ["realloc", "Could not resize array"]
</CsTest>
<CsoundSynthesizer>
<CsInstruments>
sr = 44100
ksmps = 16
nchnls = 1

instr 1
  SSource[] fillarray "a", "a"
  SSlice[] init 2
  prints "Output unchanged\n"
  kStart init 0
  kEnd init 1
  kCycle timeinstk

  SSlice slicearray SSource, kStart, kEnd

  ; The source becomes longer only during performance. The destination still
  ; has the short default string buffer, so the copy must be rejected before
  ; string_copy_value can resize it.
  if kCycle == 1 then
    SSource[0] = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"
  endif
endin
</CsInstruments>
<CsScore>
i 1 0 0.1
</CsScore>
</CsoundSynthesizer>
