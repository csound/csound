<CsTest>
description = "Copy removal keeps k-rate and a-rate values, in instruments and UDOs"
args = ["-n", "-d", "-m0", "--run-unit-tests", "--optimize=none", "--optimize-copy-removal"]
[expect]
exit = 0
output = ["performance copies passed"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
</CsOptions>
<CsInstruments>
sr = 48000
ksmps = 16
nchnls = 1
0dbfs = 1

; The caller passes one variable as both inputs of this UDO, and k by reference.
opcode Shared(first:a, second:a, gain:k):a
  first = first * gain
  second = second + 1
  gain = gain + 1
  result:a = first - second * 0.5
  xout result
endop

; Runs once for each sample of the caller's block.
opcode Local, k, k
  setksmps 1
  kIn xin
  kState init 0
  kState = kState + kIn
  xout kState
endop

instr 1
  ; Each calculation can write directly to its variable, even in place.
  kBase init p4
  kValue = kBase + 1
  kValue = 20 - kValue
  assert kValue == 17
  kValue = kValue * kValue
  assert kValue == 289
  kValue = kValue / 2 % 100
  assert kValue == 44.5

  kCount init 0
  kCount = kCount + 1
  if kCount % 2 == 0 then
    kSide = kCount * 2
  else
    kSide = kCount - 5
  endif
  assert kSide == (kCount % 2 == 0 ? kCount * 2 : kCount - 5)

  kTotal Local 2
  assert kTotal == kCount * 32

  aValue upsamp kCount
  aValue = aValue * 3 + aValue
  assert k(aValue) == kCount * 4
  kGain = 2 + kCount * 0
  aShared = Shared(aValue, aValue, kGain)
  assert k(aShared) == (kCount * 8 + 1) * 0.5
  assert k(aValue) == kCount * 8 + 1
  assert kGain == 3
endin

instr 2
  prints "performance copies passed\n"
endin
</CsInstruments>
<CsScore>
i 1 0 0.01 2
i 2 0.02 0.001
e
</CsScore>
</CsoundSynthesizer>
