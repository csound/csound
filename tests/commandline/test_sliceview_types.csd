<CsTest>
description = "sliceview shares string and audio arrays"
[expect]
exit = 0
output = ["sliceview types ok"]
output_excludes = ["FAILED", "PERF ERROR", "INIT ERROR"]
</CsTest>
<CsoundSynthesizer>
<CsInstruments>
sr = 44100
ksmps = 32
nchnls = 1
0dbfs = 1

instr 1
  SArr[] fillarray "one", "two", "three", "four"
  SSlice[] sliceview SArr, 1, 2
  SSlice[0] = "TWO"
  kStringsEqual strcmpk SArr[1], "TWO"

  aArr[] init 3
  aArr[0] = 10
  aArr[1] = 20
  aArr[2] = 30
  aSlice[] sliceview aArr, 1, 2
  aSlice[0] = 7
  kFirst downsamp aArr[1]
  kLast downsamp aArr[2]

  if kStringsEqual == 0 && kFirst == 7 && kLast == 30 then
    printks "sliceview types ok\n", 0
  else
    printks "sliceview types FAILED\n", 0
    exitnowk -1
  endif
  turnoff
endin
</CsInstruments>
<CsScore>
i 1 0 0.1
</CsScore>
</CsoundSynthesizer>
