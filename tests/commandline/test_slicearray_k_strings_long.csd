<CsTest>
description = "the second k-rate slicearray call rejects a long string"
[expect]
exit = "nonzero"
stderr = ["slicearray: destination string buffer too small"]
output = ["first slice ok"]
output_excludes = ["second slice ok", "realloc", "Could not resize array"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
--nosound
</CsOptions>
<CsInstruments>
sr = 44100
ksmps = 16
nchnls = 1

instr 1
  SSource[] fillarray "a", "a"
  SSlice[]  fillarray "b", "b"
  kStart init 0
  kEnd init 1

  println("First slicearray works")

  ; This should work.
  SSlice slicearray SSource, kStart, kEnd
  println("first slice ok")

  ; The source becomes longer during performance. The destination still
  ; has the short default string buffer, so this second copy must be rejected
  ; before string_copy_value can resize it.
  if eventcycles() == 0 then
    SSource[k(0)] = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"
  endif

  ; This should fail, so "second slice ok" must not appear in the output.
  SSlice slicearray SSource, kStart, kEnd
  println("second slice ok")
  printarray(SSlice)

endin
</CsInstruments>
<CsScore>
i 1 0 0.1
</CsScore>
</CsoundSynthesizer>
