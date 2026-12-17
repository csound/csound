<CsTest>
description = "whole-array assignment rebinds a sliceview to the new source"
[expect]
exit = 0
output = ["sliceview rebind ok"]
output_excludes = ["FAILED", "PERF ERROR", "INIT ERROR"]
</CsTest>
<CsoundSynthesizer>
<CsInstruments>
sr = 44100
ksmps = 32
nchnls = 1
0dbfs = 1

instr 1
  kSource[] = [10, 20, 30, 40]
  kSlice[] sliceview kSource, 1, 2
  kOther[] = [7, 8]

  kCycle timeinstk
  if kCycle == 2 then
    kSlice[0] = 99
    ; kSlice now aliases kOther instead of taking an independent copy.
    kSlice = kOther
    kSlice[0] = 5
    if kSource[1] == 99 && kOther[0] == 5 then
      printks "sliceview rebind ok\n", 0
    else
      printks "sliceview rebind FAILED src=%f other=%f\n", 0, \
              kSource[1], kOther[0]
    endif
    turnoff
  endif
endin

</CsInstruments>
<CsScore>
i 1 0 0.2
</CsScore>
</CsoundSynthesizer>
