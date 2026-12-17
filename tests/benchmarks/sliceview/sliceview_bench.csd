<CsoundSynthesizer>
<CsInstruments>
sr = 48000
ksmps = 32
nchnls = 1
0dbfs = 1

; Compare iterating over fixed-size windows of a large array:
;   - sliceview: create/update a shared view, then process it
;   - slicearray: copy each window into owned storage, then process it
;
; The Csound-level loop visits windows only. Each window is processed by the
; whole-array sumarray opcode, so there is no per-element Csound loop.
; The reported time is the best of REPS runs.
;
; Edit the constants below to change the workload. N should be a multiple of W
; so every window has the same length. Run without -I: printf does not emit its
; output in i-time-only mode.

instr 1
  iN init 2048000                    ; total elements (2000 * 1024)
  iW init 1024                       ; window size
  iReps init 5
  iBig[] init iN
  iViewW[] init iW
  iCopyW[] init iW

  ; Fill the source with known values.
  iIdx init 0
  while iIdx < iN do
    iBig[iIdx] = iIdx
    iIdx += 1
  od

  iSum init 0
  iChecksum init 0

  ; Warm both paths.
  iViewW sliceview iBig, 0, iW - 1
  iSum sumarray iViewW
  iCopyW slicearray iBig, 0, iW - 1
  iSum sumarray iCopyW

  iViewBest init 1000000
  iCopyBest init 1000000
  iWindows init 0

  iRep init 0
  while iRep < iReps do
    ; --- shared view path ---
    iStart init 0
    iEnd init iW - 1
    iCount init 0
    iT0 rtclock
    while iEnd < iN do
      iViewW sliceview iBig, iStart, iEnd
      iSum sumarray iViewW
      iChecksum += iSum
      iStart += iW
      iEnd += iW
      iCount += 1
    od
    iT1 rtclock
    iViewBest = (iT1 - iT0 < iViewBest) ? iT1 - iT0 : iViewBest
    iWindows = iCount

    ; --- copying slicearray path ---
    iStart = 0
    iEnd = iW - 1
    iT0 rtclock
    while iEnd < iN do
      iCopyW slicearray iBig, iStart, iEnd
      iSum sumarray iCopyW
      iChecksum += iSum
      iStart += iW
      iEnd += iW
    od
    iT1 rtclock
    iCopyBest = (iT1 - iT0 < iCopyBest) ? iT1 - iT0 : iCopyBest

    iRep += 1
  od

  printf("N=%d W=%d windows=%d reps=%d\n", 1, iN, iW, iWindows, iReps)
  printf("sliceview  best=%.6f s  (%.3f ms/window)\n", 1, \
         iViewBest, 1000 * iViewBest / iWindows)
  printf("slicearray best=%.6f s  (%.3f ms/window)\n", 1, \
         iCopyBest, 1000 * iCopyBest / iWindows)
  printf("copy/view time ratio=%.3f  (higher is better for sliceview)\n", 1, \
         iCopyBest / iViewBest)
  printf("checksum=%.1f\n", 1, iChecksum)
endin
</CsInstruments>
<CsScore>
i 1 0 0.01
e
</CsScore>
</CsoundSynthesizer>
