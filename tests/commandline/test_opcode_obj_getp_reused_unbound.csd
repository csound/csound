<CsTest>
description = "getp refuses an object recreated for the same opcode before its new inputs and outputs are bound"

[expect]
exit = "nonzero"
output = ["first: 3"]
output_excludes = ["getp before bind:"]
stderr = ["object not initialised"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 1000
ksmps = 10

instr 1
  object:Opcode = create(opcoderef("abs"), 4)
  first:i init object, -3
  prints "first: %g\n", first
  object = create(opcoderef("abs"), 4)
  stale:i getp object, 0
  prints "getp before bind: %g\n", stale
endin
</CsInstruments>
<CsScore>
i 1 0 0.05
e
</CsScore>
</CsoundSynthesizer>
