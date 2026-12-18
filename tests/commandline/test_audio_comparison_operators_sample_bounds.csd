<CsTest>
description = "audio comparisons clear samples outside a sample-accurate note's block bounds"

[expect]
exit = 0
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0 --sample-accurate
</CsOptions>
<CsInstruments>
sr = 32
ksmps = 16
nchnls = 1
0dbfs = 1

gaSig init 0
gkChecks init 0

; The pattern puts true comparisons in the inactive regions at both ends of a
; note while also mixing true and false values inside its active samples.
instr Feed
  kValues[] fillarray 1, 2, 3, 4, 5, -8, -7, -6, -5, -4, -3, 6, 7, 8, 9, 10
  gaSig = a(kValues)
endin

; Starting at sample 5 gives a first-block ksmps_offset of 5. Ending at sample
; 25 leaves the final block active only through index 8, with ksmps_no_end 7.
instr Check
  iStart = round(p2 * sr)
  iEnd = iStart + round(p3 * sr)
  kBlockStart init floor(iStart / ksmps) * ksmps
  kValues[] fillarray 1, 2, 3, 4, 5, -8, -7, -6, -5, -4, -3, 6, 7, 8, 9, 10
  kZero = 0

  kIndex = 0
  while kIndex < ksmps do
    kGlobalSample = kBlockStart + kIndex
    kActive = (kGlobalSample >= iStart && kGlobalSample < iEnd ? 1 : 0)
    kValue = kValues[kIndex]
    kGE = 0
    kLE = 0
    kAA = 0
    if kActive != 0 then
      if kValue >= 0 then
        kGE = 1
      endif
      if kZero >= kValue then
        kLE = 1
      endif
      kAA = 1
    endif
    ; Read the expression results directly: assigning them to local audio
    ; variables first would clear the inactive samples outside the operator.
    kGotAK = vaget(kIndex, gaSig >= kZero)
    kGotKA = vaget(kIndex, kZero >= gaSig)
    kGotAA = vaget(kIndex, gaSig >= gaSig)
    if kGotAK != kGE || kGotKA != kLE || kGotAA != kAA then
      printf("FAIL sample %d index %d active %d: AK %g/%g KA %g/%g AA %g/%g\n", \
        1, kGlobalSample, kIndex, kActive, kGotAK, kGE, kGotKA, kLE, kGotAA, kAA)
      exitnowk -1
    endif
    kIndex += 1
  od
  kBlockStart += ksmps
  gkChecks += 1
endin

instr Finish
  if i(gkChecks) != 2 then
    printf("FAIL: %d sample-bound blocks checked, expected 2\n", 1, i(gkChecks))
    exitnow -1
  endif
endin
</CsInstruments>
<CsScore>
i "Feed" 0 1
i "Check" [5/32] [20/32]
i "Finish" 1 .0625
e
</CsScore>
</CsoundSynthesizer>
