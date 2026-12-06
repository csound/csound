<CsTest>
description = "slicearray with k-rate bounds reslices without allocating at perf time"
args = []
[expect]
exit = 0
output = ["k-rate slicearray grew to 4 elements"]
output_excludes = ["warning: realloc", "PERF ERROR", "Array too small", "runtime error:"]
[profiles.wasm]
skip = "The command-line WASI runtime does not support --realtime."
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-odac -+rtaudio=null -d -m4 --realtime
</CsOptions>
<CsInstruments>
sr = 8000
ksmps = 16
nchnls = 1
0dbfs = 1

instr 1
  kSource[] init 4
  kSource[0] = 10
  kSource[1] = 20
  kSource[2] = 30
  kSource[3] = 40

  ; Reserve the largest slice at init. The k-rate bounds below may only
  ; change the length within this capacity during performance.
  kSlice[] init 4
  kStart init 0
  kEnd init 1
  kSlice slicearray kSource, kStart, kEnd

  kCycle timeinstk
  kLen lenarray kSlice
  if kCycle == 1 then
    if kLen != 2 || kSlice[0] != 10 || kSlice[1] != 20 then
      printks "bad first k-rate slice: len=%d\n", 0, kLen
      exitnowk -1
    endif
  endif
  if kCycle == 2 then
    kStart = 0
    kEnd = 3
  endif
  if kCycle == 3 then
    ; A variable index keeps the read in the performance pass: constant
    ; indices are evaluated at init, when the slice still has two elements.
    kLastIndex init 3
    kLastVal = kSlice[kLastIndex]
    if kLen != 4 || kSlice[0] != 10 || kLastVal != 40 then
      printks "bad second k-rate slice: len=%d\n", 0, kLen
      exitnowk -1
    endif
    printks "k-rate slicearray grew to 4 elements\n", 0
    turnoff
  endif
endin
</CsInstruments>
<CsScore>
i 1 0 .1
e
</CsScore>
</CsoundSynthesizer>
