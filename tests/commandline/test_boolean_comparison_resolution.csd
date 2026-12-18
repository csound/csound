<CsTest>
description = "plain boolean comparisons resolve i-rate, k-rate and string overloads"

[expect]
exit = 0
output = ["plain comparisons checked"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 1000
ksmps = 1
nchnls = 1
giInitChecks init 0
gkChecks init 0

instr 1
  iLeft = 2
  iRight = 3
  bLT:b = iLeft < iRight
  bGE:b = iLeft >= iRight
  bAnd:b = iLeft < iRight && iRight > 0
  bOr:b = iLeft == 99 || iRight == 3
  SLeft strcpy "alpha"
  SRight strcpy "alpha"
  SOther strcpy "beta"
  bEq:b = SLeft == SRight
  bNeq:b = SLeft == SOther
  if !bLT || bGE || !bAnd || !bOr || !bEq || bNeq then
    prints "FAIL init comparisons\n"
    exitnow -1
  endif
  giInitChecks = 1
endin

instr 2
  kCycle = timeinstk()
  bLT:B = kCycle < 4
  bAnd:B = kCycle >= 1 && kCycle <= 2
  bOr:B = kCycle == 1 || kCycle == 3
  kLTCount init 0
  kAndCount init 0
  kOrCount init 0
  if bLT then
    kLTCount += 1
  endif
  if bAnd then
    kAndCount += 1
  endif
  if bOr then
    kOrCount += 1
  endif
  if kCycle == 5 then
    if kLTCount != 3 || kAndCount != 2 || kOrCount != 2 then
      printks "FAIL perf comparisons: %g %g %g\n", 0, \
        kLTCount, kAndCount, kOrCount
      exitnowk -1
    endif
    gkChecks += 1
  endif
endin

instr 99
  if i(giInitChecks) != 1 || i(gkChecks) != 1 then
    prints "FAIL: comparison groups checked %d, %d; expected 1, 1\n", \
      i(giInitChecks), i(gkChecks)
    exitnow -1
  endif
  prints "plain comparisons checked\n"
endin
</CsInstruments>
<CsScore>
i 1 0 0
i 2 0 .01
i 99 .011 .001
e
</CsScore>
</CsoundSynthesizer>
