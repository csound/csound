<CsTest>
description = "sliceview shares Complex arrays bidirectionally and follows k-rate bounds"
[expect]
exit = 0
output = ["complex sliceview ok"]
output_excludes = ["FAILED", "PERF ERROR", "INIT ERROR"]
</CsTest>
<CsoundSynthesizer>
<CsInstruments>
sr = 44100
ksmps = 16
nchnls = 1

instr 1
  kSrc:Complex[] init 4

  kView:Complex[] sliceview kSrc, 1, 2
  kStart init 0
  kEnd init 1
  kMoving:Complex[] sliceview kSrc, kStart, kEnd

  kZero init 0
  kOne init 1
  kTwo init 2
  kCycle timeinstk

  if kCycle == 1 then
    ; Complex array assignment is a performance-rate operation, so keep the
    ; initial values in the first cycle; an array literal would reassign them
    ; on every cycle and overwrite the view write below.
    kSrc[0] = complex(1, 0)
    kSrc[1] = complex(2, 0)
    kSrc[2] = complex(3, 0)
    kSrc[3] = complex(4, 0)
    kView[kZero] = complex(9, 5)
    kSrc[kTwo] = complex(7, 6)
    kLen lenarray kView
    if kLen != 2 || real(kSrc[kOne]) != 9 || imag(kSrc[kOne]) != 5 || \
       real(kView[kOne]) != 7 || imag(kView[kOne]) != 6 then
      println("complex sliceview FAILED write-through")
      exitnowk -1
    endif
  endif

  if kCycle == 2 then
    kStart = 1
    kEnd = 3
  endif

  if kCycle == 3 then
    kMLen lenarray kMoving
    if kMLen == 3 && real(kMoving[kZero]) == 9 && \
       real(kMoving[kTwo]) == 4 then
      println("complex sliceview ok")
    else
      println("complex sliceview FAILED k-rate len=%d first=%f last=%f", \
              kMLen, real(kMoving[kZero]), real(kMoving[kTwo]))
      exitnowk -1
    endif
    turnoff
  endif
endin
</CsInstruments>
<CsScore>
i 1 0 0.2
</CsScore>
</CsoundSynthesizer>
