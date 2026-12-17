<CsTest>
description = "i-rate slicearray may grow a string buffer outside realtime"
[expect]
exit = 0
output = ["string growth ok"]
output_excludes = ["FAILED", "PERF ERROR", "INIT ERROR"]
</CsTest>
<CsoundSynthesizer>
<CsInstruments>
sr = 44100
ksmps = 16
nchnls = 1

instr 1
  SSource[] fillarray "a", "a"
  SSlice[] init 2
  kCycle timeinstk

  ; i-rate bounds use tabslice_perf.
  SSlice slicearray SSource, 0, 1

  if kCycle == 1 then
    SSource[0] = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"
  endif

  if kCycle == 2 then
    kEqual strcmpk SSlice[0], "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"
    if kEqual == 0 then
      println("string growth ok")
    else
      println("string growth FAILED %s", SSlice[0])
    endif
    turnoff
  endif
endin
</CsInstruments>
<CsScore>
i 1 0 0.1
</CsScore>
</CsoundSynthesizer>
