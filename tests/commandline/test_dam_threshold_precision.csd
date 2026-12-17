<CsTest>
description = "dam retains level differences smaller than the spacing of the rounded threshold"
[expect]
exit = 0
output = ["threshold precision passed"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 48000
ksmps = 32
nchnls = 1
0dbfs = 1
gkChecks init 0

instr CheckThreshold
  aInput = p4
  kCycle timeinstk
  ; Replace the full detector history before setting a near-equal threshold.
  kThreshold = kCycle < 33 ? 0 : p5
  aOutput dam aInput, kThreshold, p6, p7, 0, 0
  kOutput downsamp aOutput
  iRounded = 1 + 2 ^ (-25)
  iExpected = iRounded == 1 ? p8 : p9
  if kCycle == 34 then
    if !(abs(kOutput / iExpected - 1) < .0001) then
      printks "Expected output %g near the threshold, got %g\n", 0, iExpected, kOutput
      exitnowk -1
    endif
    gkChecks += 1
  endif
endin

instr Done
  if i(gkChecks) != 3 then
    exitnow -1
  endif
  prints "threshold precision passed\n"
endin
</CsInstruments>
<CsScore>
i "CheckThreshold" 0 .025 0.26540985703468323 0.18767309188842773 10000000 1 0.332910657 0.51734558
i "CheckThreshold" 0 .025 1.1489981412887573 0.81246435642242432 1 1e-8 0.0871373266 1.14899814
i "CheckThreshold" 0 .025 1.3890535196931964e24 4.9110456899782576e23 -1 1 3.58259178e16 -3.56529398e16
i "Done" .03 .005
e
</CsScore>
</CsoundSynthesizer>
