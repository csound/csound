<CsTest>
description = "k-rate slicearray copies short strings without allocating"
[expect]
exit = 0
output = ["short string slice ok"]
output_excludes = ["FAILED", "PERF ERROR", "INIT ERROR", "realloc"]
</CsTest>
<CsoundSynthesizer>
<CsInstruments>
sr = 44100
ksmps = 16
nchnls = 1

instr 1
  SSource[] fillarray "abc", "def"
  SSlice[] init 2
  kStart init 0
  kEnd init 1
  kCycle timeinstk

  SSlice slicearray SSource, kStart, kEnd

  if kCycle == 1 then
    ; Change the source after the first performance copy. The next control
    ; block must show the new values, proving the copy runs at performance and
    ; is not just the initialization result.
    SSource[0] = "ghi"
    SSource[1] = "jkl"
  endif

  if kCycle == 2 then
    kEqual0 strcmpk SSlice[0], "ghi"
    kEqual1 strcmpk SSlice[1], "jkl"
    if kEqual0 == 0 && kEqual1 == 0 then
      println("short string slice ok")
    else
      println("short string slice FAILED %s %s", SSlice[0], SSlice[1])
    endif
    turnoff
  endif
endin
</CsInstruments>
<CsScore>
i 1 0 0.1
</CsScore>
</CsoundSynthesizer>
