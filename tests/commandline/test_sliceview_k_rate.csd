<CsTest>
description = "sliceview with k-rate bounds re-slices without allocating or copying"
args = []
[expect]
exit = 0
output = ["sliceview k-rate ok"]
output_excludes = ["realloc", "PERF ERROR", "INIT ERROR", "Array too small"]
[profiles.wasm]
skip = "The command-line WASI runtime does not support --realtime."
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-odac -+rtaudio=null -d -m4 --realtime
</CsOptions>
<CsInstruments>
sr = 44100
ksmps = 16
nchnls = 1
0dbfs = 1

instr 1
  kSource[] fillarray 10, 20, 30, 40, 50
  kStart init 1
  kEnd init 2
  kSlice[] sliceview kSource, kStart, kEnd
  kCycle timeinstk
  kFirstIndex init 0
  kLastIndex init 4
  if kCycle == 1 then
    kLen lenarray kSlice
    if kLen != 2 || kSlice[kFirstIndex] != 20 then
      printks "sliceview k-rate FAILED at cycle 1\n", 0
      exitnowk -1
    endif
  endif
  if kCycle == 2 then
    kStart = 0
    kEnd = 4
  endif
  if kCycle == 3 then
    kLen lenarray kSlice
    if kLen != 5 || kSlice[kLastIndex] != 50 then
      printks "sliceview k-rate FAILED at cycle 3\n", 0
      exitnowk -1
    endif
    kSlice[kLastIndex] = 123
    if kSource[4] != 123 then
      printks "sliceview k-rate FAILED write-through\n", 0
      exitnowk -1
    endif
    printks "sliceview k-rate ok\n", 0
    turnoff
  endif
endin
</CsInstruments>
<CsScore>
i 1 0 0.2
</CsScore>
</CsoundSynthesizer>
