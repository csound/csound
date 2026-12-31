<CsTest>
description = "run tests the signature of every object: one replaced after init, which takes an array whole and not split into scalars, stops the note, and objects of two opcodes with one signature run"

[expect]
exit = 1
stderr = ["opcode object array signature changed since init"]
output = ["two opcodes ran 6 8 5", "the next note ran"]
output_excludes = ["changed ran", "Segmentation fault", "AddressSanitizer"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 1000
ksmps = 10

opcode Whole(values:k[]):k
  xout values[0]
endop

opcode Double(value:k):k
  xout value * 2
endop

opcode Same(value:k):k
  xout value
endop

; run has seen three objects that take scalars when the last one is replaced
instr 1
  objects:Opcode[] = create(opcoderef("Double"), 3)
  other:Opcode = create(opcoderef("Whole"))
  values:k[] fillarray 3, 4, 5
  outputs:k[] init 3
  first:k = run(other, values) ; it needs an init of its own
  outputs run objects, values
  objects[2] = other
  printks "changed ran %g\n", 0, outputs[2]
endin

instr 2
  objects:Opcode[] = create(opcoderef("Double"), 3)
  other:Opcode = create(opcoderef("Same"))
  objects[2] = other
  values:k[] fillarray 3, 4, 5
  outputs:k[] init 3
  outputs run objects, values
  printks "two opcodes ran %g %g %g\n", 0, outputs[0], outputs[1], outputs[2]
endin

instr 3
  prints "the next note ran\n"
endin

</CsInstruments>
<CsScore>
i 1 0 0.1
i 2 0.1 0.1
i 3 0.2 0.1
e
</CsScore>
</CsoundSynthesizer>
