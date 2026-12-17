<CsTest>
description = "classic xin UDOs receive an independent copy of a sliceview argument"
[expect]
exit = 0
output = ["sliceview classic udo copy ok"]
output_excludes = ["FAILED", "PERF ERROR", "INIT ERROR"]
</CsTest>
<CsoundSynthesizer>
<CsInstruments>
sr = 44100
ksmps = 32
nchnls = 1

opcode WriteClassic, 0, k[]
  karr[] xin
  karr[0] = 999
endop

instr 1
  kSource[] fillarray 10, 20, 30
  kSlice[] sliceview kSource, 1, 2
  kCycle timeinstk

  if kCycle == 1 then
    WriteClassic kSlice
    ; The classic UDO worked on a copy, so the caller is unchanged.
    if kSource[1] == 20 && kSlice[0] == 20 then
      ; The caller's variable is still a live view.
      kSlice[0] = 77
      if kSource[1] == 77 then
        printks "sliceview classic udo copy ok\n", 0
      else
        printks "sliceview classic udo FAILED view=%f source=%f\n", 0, \
                kSlice[0], kSource[1]
      endif
    else
      printks "sliceview classic udo FAILED source=%f slice=%f\n", 0, \
              kSource[1], kSlice[0]
    endif
    turnoff
  endif
endin
</CsInstruments>
<CsScore>
i 1 0 0.1
</CsScore>
</CsoundSynthesizer>
