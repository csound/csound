<CsTest>
description = "sliceview refuses a same-size whole-array assignment to a source with live views"
[expect]
exit = 0
output = ["destination has live shared slices", "sliceview assign source refused ok"]
output_excludes = ["sliceview assign source FAILED"]
</CsTest>
<CsoundSynthesizer>
<CsInstruments>
sr = 44100
ksmps = 32
nchnls = 1

instr 1
  iSource[] fillarray 10, 20, 30, 40
  iSlice[] sliceview iSource, 1, 2
  iOther[] fillarray 1, 2, 3, 4
  ; The same total size would fit the existing buffer, but the live view
  ; still pins the source. The copy is refused and the source is unchanged.
  iSource = iOther
  if iSource[0] == 10 && iSource[1] == 20 && iSlice[0] == 20 then
    print "sliceview assign source refused ok"
  else
    print "sliceview assign source FAILED"
  endif
endin
</CsInstruments>
<CsScore>
i 1 0 0.1
</CsScore>
</CsoundSynthesizer>
