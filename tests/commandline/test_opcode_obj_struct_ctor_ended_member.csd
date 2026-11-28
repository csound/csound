<CsTest>
description = "a struct constructor rejects an ended Opcode member"

[expect]
exit = "nonzero"
stderr_regex = ["could not initialise struct member"]
output_excludes = ["ctor succeeded"]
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

struct Holder opc:Opcode

opcode MakeObj(x:i):Opcode
  object:Opcode = create(opcoderef("Twice"))
  unused:k init object, 1
  xout object
endop

instr 1
  saved@global:Opcode = MakeObj(1)
endin

instr 2
  target:Holder init saved
  prints "ctor succeeded\n"
endin
</CsInstruments>
<CsScore>
i 1 0 0.05
i 2 0.1 0.05
e
</CsScore>
</CsoundSynthesizer>
