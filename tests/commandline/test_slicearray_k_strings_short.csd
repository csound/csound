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

  if kCycle == 2 then
    if SSlice[0] == "abc" && SSlice[1] == "def" then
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
