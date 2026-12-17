<CsTest>
description = "a struct copy reports a failed independent copy of nested Opcode data"

[expect]
exit = "nonzero"
stderr_regex = ["could not copy structured value"]
output = ["live copy succeeded"]
output_excludes = ["assignment succeeded", "array copy failed"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 1000
ksmps = 10

opcode Twice(value:k):k
  xout value * 2
endop

struct Inner opc:Opcode
struct Outer items:Inner[]

saved@global:Outer init

instr 1
  object:Opcode = create(opcoderef("Twice"))
  unused:k init object, 1
  inner:Inner init object
  items:Inner[] init 1
  items[0] = inner
  outer:Outer init items
  saved = outer
endin

instr 2
  target:Outer init saved
  prints "assignment succeeded\n"
endin

instr 3
  live:Outer init saved
  prints "live copy succeeded\n"
endin
</CsInstruments>
<CsScore>
i 1 0 0.05
i 3 0.01 0.01
i 2 0.1 0.05
e
</CsScore>
</CsoundSynthesizer>
