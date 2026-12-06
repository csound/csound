<CsTest>
description = "sliceview shares storage and writes through in both directions"
[expect]
exit = 0
output = ["sliceview write-through ok"]
output_excludes = ["FAILED", "PERF ERROR", "INIT ERROR"]
</CsTest>
<CsoundSynthesizer>
<CsInstruments>
sr = 44100
ksmps = 32
nchnls = 1
0dbfs = 1

instr 1
  kSource[] fillarray 10, 20, 30, 40, 50
  kSlice[] sliceview kSource, 1, 3
  kLen lenarray kSlice
  ; Omitting end follows the source's last element.
  kTail[] sliceview kSource, 3
  kTailLen lenarray kTail
  ; A negative end also means the last element.
  kNeg[] sliceview kSource, 1, -1
  kNegLen lenarray kNeg
  ; A start at the source length gives a zero-length slice.
  kEmpty[] sliceview kSource, 5, -1
  kEmptyLen lenarray kEmpty
  ; Views can themselves be sliced.
  kOuter[] sliceview kSource, 1, 3
  kInner[] sliceview kOuter, 2, 2
  kInnerLen lenarray kInner

  ; Element writes through the view reach the source.
  kSlice[0] = 99
  ; Element writes through the source are visible in the view.
  kSource[2] = 77
  ; Nested view writes reach the original source.
  kInner[0] = 55
  ; Ordinary assignment still makes an independent copy.
  kCopy[] = kSlice
  kCopy[0] = -1
  if kLen == 3 && kSource[1] == 99 && kSlice[1] == 77 && \
     kCopy[0] == -1 && kSource[1] == 99 && \
     kTailLen == 2 && kNegLen == 4 && kEmptyLen == 0 && \
     kInnerLen == 1 && kSource[3] == 55 then
    printks "sliceview write-through ok\n", 0
  else
    printks "sliceview write-through FAILED\n", 0
    exitnowk -1
  endif
  turnoff
endin
</CsInstruments>
<CsScore>
i 1 0 0.1
</CsScore>
</CsoundSynthesizer>
