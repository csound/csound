<CsoundSynthesizer>
<CsInstruments>
sr = 48000
ksmps = 32
nchnls = 1
0dbfs = 1

; Compare a for-in loop over a literal range with the equivalent while loop:
;
;   for i in [0 ... N-1] do ... od
;   i = 0
;   while i <= N-1 do ... od
;
; On builds that lower the range to genarray, the for-in form allocates and
; fills an N-element array before iterating. On builds that lower it to a
; counter, the for-in form allocates nothing and one loop opcode does the
; increment, test and branch, so it costs no more than the while loop below.
; Run this same file against a baseline and a candidate build.
;
; The range is large on purpose: the cost of allocating the array grows with N,
; while the counter loop allocates nothing.
; REPS is the best-of count for the i-time workload, and the number of
; repeated loops run inside a single control period for the k-time workload.
;
; Run without -I: printf does not emit its output in i-time-only mode.

instr 1
  iN init 1000000
  iReps init 5

  iRangeChecksum init 0
  iWhileChecksum init 0

  ; --- counter-backed range loop ---
  iBestRange init 1e9
  iRep init 0
  while iRep < iReps do
    iSum = 0
    iT0 rtclock
    for i in [0 ... iN-1] do
      iSum += i
    od
    iT1 rtclock
    iBestRange = (iT1 - iT0 < iBestRange) ? iT1 - iT0 : iBestRange
    iRangeChecksum += iSum
    iRep += 1
  od

  ; --- while loop over the same values ---
  iBestWhile init 1e9
  iRep = 0
  while iRep < iReps do
    iSum = 0
    iIdx = 0
    iT0 rtclock
    while iIdx <= iN-1 do
      iSum += iIdx
      iIdx += 1
    od
    iT1 rtclock
    iBestWhile = (iT1 - iT0 < iBestWhile) ? iT1 - iT0 : iBestWhile
    iWhileChecksum += iSum
    iRep += 1
  od

  printf("i-time N=%d reps=%d\n", 1, iN, iReps)
  printf("for   best=%.6f s  (%.1f ns/iteration)\n", 1, \
         iBestRange, 1e9 * iBestRange / iN)
  printf("while best=%.6f s  (%.1f ns/iteration)\n", 1, \
         iBestWhile, 1e9 * iBestWhile / iN)
  printf("for/while time ratio=%.3f  (1.0 means the loop costs nothing extra)\n", 1, \
         iBestRange / iBestWhile)
  iMatch:i = (iRangeChecksum == iWhileChecksum) ? 1 : 0
  printf("range checksum=%.1f\n", 1, iRangeChecksum)
  printf("while checksum=%.1f\n", 1, iWhileChecksum)
  printf("checksums match=%d\n", 1, iMatch)
endin

instr 2
  kN init 100000
  kReps init 5

  kRangeChecksum:k = 0
  kWhileChecksum:k = 0

  ; --- counter-backed range loop ---
  kBestRange:k = 1e9
  kRep:k = 0
  while kRep < kReps do
    kSum:k = 0
    kT0:k rtclock
    for k:k in [0 ... kN-1] do
      kSum += k
    od
    kT1:k rtclock
    kBestRange = (kT1 - kT0 < kBestRange) ? kT1 - kT0 : kBestRange
    kRangeChecksum += kSum
    kRep += 1
  od

  ; --- while loop over the same values ---
  kBestWhile:k = 1e9
  kRep = 0
  while kRep < kReps do
    kSum = 0
    kIdx:k = 0
    kT0 rtclock
    while kIdx <= kN-1 do
      kSum += kIdx
      kIdx += 1
    od
    kT1 rtclock
    kBestWhile = (kT1 - kT0 < kBestWhile) ? kT1 - kT0 : kBestWhile
    kWhileChecksum += kSum
    kRep += 1
  od

  printf("k-time N=%d reps=%d\n", 1, kN, kReps)
  printf("for   best=%.6f s  (%.1f ns/iteration)\n", 1, \
         kBestRange, 1e9 * kBestRange / kN)
  printf("while best=%.6f s  (%.1f ns/iteration)\n", 1, \
         kBestWhile, 1e9 * kBestWhile / kN)
  printf("for/while time ratio=%.3f  (1.0 means the loop costs nothing extra)\n", 1, \
         kBestRange / kBestWhile)
  kMatch:k = (kRangeChecksum == kWhileChecksum) ? 1 : 0
  printf("range checksum=%.1f\n", 1, kRangeChecksum)
  printf("while checksum=%.1f\n", 1, kWhileChecksum)
  printf("checksums match=%d\n", 1, kMatch)
  turnoff
endin

</CsInstruments>
<CsScore>
i 1 0 0.01
i 2 0.01 0.1
e
</CsScore>
</CsoundSynthesizer>
