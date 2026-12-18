<CsTest>
description = "comparison operators with audio operands produce audio 0/1 signals"

[expect]
exit = 0
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 1024
ksmps = 16
nchnls = 1
0dbfs = 1

opcode Check(kCond:B, SMsg:S, kIndex:k):void
  if !kCond then
    printks "FAIL %s at %d\n", 0, SMsg, kIndex
    exitnowk -1
  endif
endop

instr 1
  aSig init 0
  kN = 0
  while kN < ksmps do
    vaset kN - 8, kN, aSig
    kN += 1
  od

  iZero = 0
  kZero = 0
  aZero init 0
  aPos init 1
  kPos = 1

  aConst init 0
  aConst = aSig >= 0
  aI init 0
  aI = aSig >= iZero
  aK init 0
  aK = aSig >= kZero
  aA init 0
  aA = aSig >= aZero

  aRevA init 0
  aRevA = aPos >= aSig
  aRevK init 0
  aRevK = kPos >= aSig
  aRevI init 0
  aRevI = iZero >= aSig

  aLT init 0
  aLT = aSig < aPos
  aLE init 0
  aLE = aSig <= 0
  aEQ init 0
  aEQ = aSig == iZero
  aNE init 0
  aNE = aSig != iZero
  aGT init 0
  aGT = aSig > aZero

  kN = 0
  while kN < ksmps do
    kX = kN - 8
    kGE = (kX >= 0 ? 1 : 0)
    kPosGE = (1 >= kX ? 1 : 0)
    kZeroGE = (0 >= kX ? 1 : 0)
    kLT = (kX < 1 ? 1 : 0)
    kLE = (kX <= 0 ? 1 : 0)
    kEQ = (kX == 0 ? 1 : 0)
    kNE = (kX != 0 ? 1 : 0)
    kGT = (kX > 0 ? 1 : 0)
    Check(vaget(kN, aConst) == kGE, "constant right", kN)
    Check(vaget(kN, aI) == kGE, "i right", kN)
    Check(vaget(kN, aK) == kGE, "k right", kN)
    Check(vaget(kN, aA) == kGE, "audio right", kN)
    Check(vaget(kN, aRevA) == kPosGE, "audio left", kN)
    Check(vaget(kN, aRevK) == kPosGE, "k left", kN)
    Check(vaget(kN, aRevI) == kZeroGE, "i left", kN)
    Check(vaget(kN, aLT) == kLT, "<", kN)
    Check(vaget(kN, aLE) == kLE, "<=", kN)
    Check(vaget(kN, aEQ) == kEQ, "==", kN)
    Check(vaget(kN, aNE) == kNE, "!=", kN)
    Check(vaget(kN, aGT) == kGT, ">", kN)
    kN += 1
  od
endin
</CsInstruments>
<CsScore>
i 1 0 0.05
e
</CsScore>
</CsoundSynthesizer>
