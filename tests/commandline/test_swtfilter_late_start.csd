<CsTest>
description = "swtfilter late a-rate start filters existing frames with active controls"

[expect]
exit = 0
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 32000
ksmps = 8
nchnls = 1
0dbfs = 1
gkChecks init 0

instr 1
  aInput = 0.25
  gwIn@global:swt swtanal aInput, 32, 32, 1, 2, 4, 0, 0, 1
endin

instr 2
  aMode = 3
  aBand = 0
  aSlope = 64
  wFiltered:swt swtfilter gwIn, aMode, aBand, aSlope
  kInput:k[] swtget gwIn, 0
  kOutput:k[] swtget wFiltered, 0
  kCycle init 0
  kCycle += 1
  if kCycle <= 5 then
    kNonzero = 0
    kIndex = 0
    while kIndex < 32 do
      if abs(kOutput[kIndex]) > 0.000001 then
        printks "swtfilter late-start a-rate gain failed: cycle=%d index=%d got=%g\n", 0, kCycle, kIndex, kOutput[kIndex]
        exitnowk(-1)
      endif
      if abs(kInput[kIndex]) > 0.01 then
        kNonzero = 1
      endif
      kIndex += 1
    od
    if kNonzero == 0 then
      printks "swtfilter late-start test has no source energy\n", 0
      exitnowk(-1)
    endif
    gkChecks += 1
  endif
endin

instr 9
  if i(gkChecks) != 5 then
    prints "swtfilter late-start a-rate checks did not complete: %d\n", i(gkChecks)
    exitnow(-1)
  endif
endin
</CsInstruments>
<CsScore>
i 1 0 0.04
i 2 0.01 0.01
i 9 0.03 0.01
e
</CsScore>
</CsoundSynthesizer>
