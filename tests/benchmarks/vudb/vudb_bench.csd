<CsoundSynthesizer>
<CsInstruments>
sr = 48000
ksmps = 64
nchnls = 1
0dbfs = 1

; Compare the built-in vudb opcode against the reference pure Csound chain:
;
;   kdb = lagud(dbamp(rms(aSig) + 1e-12), kKup, kKdown)
;   kdb = vudb(aSig, kKup, kKdown)
;
; The checksum comparison allows a 1 dB average difference and fails the run
; on mismatch. Per-block equivalence coverage lives in
; tests/commandline/test_vudb_equivalence.csd.
;
; The k-rate loops repeat the opcode calls within one control period so the
; timing is dominated by audio-block processing rather than control-cycle
; overhead. Each call processes ksmps samples. Both paths are warmed once per
; control period, their checksums are kept separately, and the reported time is
; the best of all repetitions. Run without -I: printf does not emit output in
; i-time-only mode.

instr 1
  kN init 500
  iReps init 5
  iCycles init 12

  kKup init 0.05
  kKdown init 0.5
  kCycle init 0
  kIdx init 0
  kRep init 0
  kT0 init 0
  kT1 init 0
  kBestV init 1e9
  kBestPure init 1e9
  kChecksumV init 0
  kChecksumPure init 0
  kCalls init 0
  kMatch init 0
  kdb init 0

  aSig oscili 0.5, 440
  kCycle += 1

  ; Warm both paths with the same input block.
  kdb = vudb(aSig, kKup, kKdown)
  kChecksumV += kdb
  kdb = lagud(dbamp(rms(aSig) + 1e-12), kKup, kKdown)
  kChecksumPure += kdb

  kRep = 0
  while kRep < iReps do
    ; --- built-in vudb ---
    kT0 = rtclock()
    kIdx = 0
    while kIdx < kN do
      kdb = vudb(aSig, kKup, kKdown)
      kChecksumV += kdb
      kIdx += 1
    od
    kT1 = rtclock()
    kBestV = (kT1 - kT0 < kBestV) ? kT1 - kT0 : kBestV

    ; --- pure Csound chain ---
    kT0 = rtclock()
    kIdx = 0
    while kIdx < kN do
      kdb = lagud(dbamp(rms(aSig) + 1e-12), kKup, kKdown)
      kChecksumPure += kdb
      kIdx += 1
    od
    kT1 = rtclock()
    kBestPure = (kT1 - kT0 < kBestPure) ? kT1 - kT0 : kBestPure

    kRep += 1
  od

  if kCycle == iCycles then
    kCalls = iCycles * (1 + iReps * kN)
    kMatch = (abs(kChecksumV - kChecksumPure) <= kCalls * 1.0) ? 1 : 0
    printf("N=%d ksmps=%d reps=%d cycles=%d\n", 1, \
           kN, ksmps, iReps, iCycles)
    printf("vudb best=%.6f s  (%.1f ns/call, %.2f ns/sample)\n", 1, \
           kBestV, 1e9 * kBestV / kN, \
           1e9 * kBestV / (kN * ksmps))
    printf("pure best=%.6f s  (%.1f ns/call, %.2f ns/sample)\n", 1, \
           kBestPure, 1e9 * kBestPure / kN, \
           1e9 * kBestPure / (kN * ksmps))
    printf("pure/vudb time ratio=%.3f  (higher is better for vudb)\n", 1, \
           kBestPure / kBestV)
    printf("vudb checksum=%.9g\n", 1, kChecksumV)
    printf("pure checksum=%.9g\n", 1, kChecksumPure)
    printf("checksums match=%d\n", 1, kMatch)
    if kMatch != 1 then
      printks "vudb checksum mismatch: vudb=%.9g pure=%.9g\n", 0, \
        kChecksumV, kChecksumPure
      exitnowk(-1)
    endif
    turnoff
  endif
endin
</CsInstruments>
<CsScore>
; Run for iCycles control periods plus one block of margin:
; (iCycles + 1) * ksmps / sr = 13 * 64 / 48000.
i 1 0 [13 * 64 / 48000]
e
</CsScore>
</CsoundSynthesizer>
