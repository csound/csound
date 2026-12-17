<CsTest>
description = "a new-style pass-by-reference UDO writes through a sliceview argument"
[expect]
exit = 0
output = ["sliceview udo write-through ok"]
output_excludes = ["FAILED", "PERF ERROR", "INIT ERROR"]
</CsTest>
<CsoundSynthesizer>
<CsInstruments>
sr = 44100
ksmps = 32
nchnls = 1

opcode WriteThrough(karr[]):k
  karr[0] = 999
  xout karr[0]
endop

instr 1
  kSource[] fillarray 10, 20, 30
  kSlice[] sliceview kSource, 1, 2
  kCycle timeinstk
  if kCycle == 1 then
    kOut:k = WriteThrough(kSlice)
    if kSource[1] == 999 && kSlice[0] == 999 then
      printks "sliceview udo write-through ok\n", 0
    else
      printks "sliceview udo FAILED %f %f\n", 0, kSource[1], kSlice[0]
    endif
    turnoff
  endif
endin
</CsInstruments>
<CsScore>
i 1 0 0.1
</CsScore>
</CsoundSynthesizer>
