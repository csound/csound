<CsTest>
description = "run of an Opcode array follows its arguments when, after some blocks with the same ones, other calls, setp, a UDO input or a new object change what the objects read"

[expect]
exit = 0
output = [
  "two calls: 6 11 | 105 205",
  "two calls again: 7 12 | 106 206",
  "one object twice: 6 11 6",
  "one object alone: 6 11 | 55 | 6 12",
  "setp: 6 500 | 6 500",
  "udo input: 6 11 | 105 205 | 7 12",
  "udo in the array: 6 11 | 105 205 | 6 11",
  "reinit: 6 11 | 105 205",
  "next note: 6 11",
  "next note: 105 205",
]
output_excludes = ["PERF ERROR", "Segmentation fault", "AddressSanitizer"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 1000
ksmps = 10

; lincos(0.5, a, b) is the middle of a and b

; two calls share the objects, each for several blocks at a time
instr 1
  block:k init 0
  block += 1
  objects:Opcode[] = create(opcoderef("lincos"), 2)
  small:k[] fillarray 2, 12
  large:k[] fillarray 200, 400
  a:k[] init 2
  b:k[] init 2
  other:k = block > 6 ? 12 : 10
  if block <= 3 || (block > 6 && block <= 9) then
    a run objects, 0.5, small, other
  endif
  if (block > 3 && block <= 6) || block > 9 then
    b run objects, 0.5, large, other
  endif
  if block == 6 then
    printks "two calls: %g %g | %g %g\n", 0, a[0], a[1], b[0], b[1]
  endif
  if block == 12 then
    printks "two calls again: %g %g | %g %g\n", 0, a[0], a[1], b[0], b[1]
  endif
endin

; the elements of one call share an object
instr 2
  block:k init 0
  block += 1
  shared:Opcode = create(opcoderef("lincos"))
  objects:Opcode[] = [shared, shared, shared]
  small:k[] fillarray 2, 12, 2
  a:k[] init 3
  a run objects, 0.5, small, 10
  if block == 5 then
    printks "one object twice: %g %g %g\n", 0, a[0], a[1], a[2]
  endif
endin

; one element also runs on its own
instr 3
  block:k init 0
  block += 1
  objects:Opcode[] = create(opcoderef("lincos"), 2)
  small:k[] fillarray 2, 12
  a:k[] init 2
  alone:k init 0
  before:k init 0
  a run objects, 0.5, small, 10
  if block == 4 then
    before = a[1]
    alone run objects[1], 0.5, 100, 10
    small[1] = 14
  endif
  if block == 6 then
    printks "one object alone: %g %g | %g | %g %g\n", 0, a[0], before, alone, a[0], a[1]
  endif
endin

; setp replaces an input until the next init
instr 4
  block:k init 0
  block += 1
  objects:Opcode[] = create(opcoderef("lincos"), 2)
  small:k[] fillarray 2, 12
  a:k[] init 2
  first:k init 0
  second:k init 0
  if block == 4 then
    setp(objects[1], 2, 988)
  endif
  a run objects, 0.5, small, 10
  if block == 4 then
    first = a[0]
    second = a[1]
  endif
  if block == 8 then
    printks "setp: %g %g | %g %g\n", 0, first, second, a[0], a[1]
  endif
endin

; the call is in a UDO that takes its inputs by reference, and the UDO object
; is given others
opcode Bank(values:k[], other:k):(k, k)
  objects:Opcode[] = create(opcoderef("lincos"), 2)
  a:k[] init 2
  a run objects, 0.5, values, other
  xout a[0], a[1]
endop

instr 5
  block:k init 0
  block += 1
  bank:Opcode = create(opcoderef("Bank"))
  small:k[] fillarray 2, 12
  large:k[] fillarray 200, 400
  ten:k init 10
  twelve:k init 12
  a0:k init 0
  a1:k init 0
  b0:k init 0
  b1:k init 0
  c0:k init 0
  c1:k init 0
  if block <= 3 then
    a0, a1 run bank, small, ten
  elseif block <= 6 then
    b0, b1 run bank, large, ten
  else
    c0, c1 run bank, small, twelve
  endif
  if block == 9 then
    printks "udo input: %g %g | %g %g | %g %g\n", 0, a0, a1, b0, b1, c0, c1
  endif
endin

; one object of the array is such a UDO, and has a call of its own
opcode Middle(x:k, values:k, other:k):k
  objects:Opcode[] = create(opcoderef("lincos"), 1)
  inputs:k[] init 1
  inputs[0] = values
  a:k[] init 1
  a run objects, x, inputs, other
  xout a[0]
endop

instr 6
  block:k init 0
  block += 1
  objects:Opcode[] = [create(opcoderef("lincos")), create(opcoderef("Middle"))]
  small:k[] fillarray 2, 12
  large:k[] fillarray 200, 400
  a:k[] init 2
  b:k[] init 2
  first0:k init 0
  first1:k init 0
  if block <= 3 || block > 6 then
    a run objects, 0.5, small, 10
  else
    b run objects, 0.5, large, 10
  endif
  if block == 3 then
    first0 = a[0]
    first1 = a[1]
  endif
  if block == 9 then
    printks "udo in the array: %g %g | %g %g | %g %g\n", 0, first0, first1, b[0], b[1], a[0], a[1]
  endif
endin

; init runs again after the arguments of the last pass were checked
instr 7
  block:k init 0
  block += 1
  i_pass init 0
  objects:Opcode[] = create(opcoderef("lincos"), 2)
  a:k[] init 2
  first0:k init 0
  first1:k init 0
again:
  if i_pass == 0 then
    values:k[] fillarray 2, 12
  else
    values:k[] fillarray 200, 400
  endif
  a run objects, 0.5, values, 10
  i_pass += 1
  rireturn
  if block == 3 then
    first0 = a[0]
    first1 = a[1]
    reinit again
  endif
  if block == 7 then
    printks "reinit: %g %g | %g %g\n", 0, first0, first1, a[0], a[1]
  endif
endin

; objects that outlive the notes which run them, whose memory is used again
kept@global:Opcode[] = create(opcoderef("lincos"), 2)
instr 8
  block:k init 0
  block += 1
  values:k[] fillarray p4, p5
  a:k[] init 2
  a run kept, 0.5, values, 10
  if block == 3 then
    printks "next note: %g %g\n", 0, a[0], a[1]
  endif
endin

</CsInstruments>
<CsScore>
i 1 0 0.13
i 2 0 0.06
i 3 0 0.07
i 4 0 0.09
i 5 0 0.1
i 6 0 0.1
i 7 0 0.08
i 8 0 0.04 2 12
i 8 0.05 0.04 200 400
</CsScore>
</CsoundSynthesizer>
