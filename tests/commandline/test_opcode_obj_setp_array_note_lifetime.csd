<CsTest>
description = "an Opcode[] element keeps its setp override after the first note ends"

[expect]
exit = 0
output = ["first array: 10", "later array: 10"]
output_excludes = ["Segmentation fault", "AddressSanitizer"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 1000
ksmps = 10

objects@global:Opcode[] = create(opcoderef("lincos"), 1)

instr 1
  input:k[] fillarray 0
  start:k init 0
  limit:k init 10
  override:k init 5
  results:k[] init 1
  setp objects[0], 0, override
  results run objects, input, start, limit
  printks "first array: %g\n", 0, results[0]
  turnoff
endin

instr 2
  input:k[] fillarray 0
  start:k init 0
  limit:k init 10
  results:k[] init 1
  results run objects, input, start, limit
  printks "later array: %g\n", 0, results[0]
  turnoff
endin
</CsInstruments>
<CsScore>
i 1 0 0.1
i 2 0.3 0.1
e
</CsScore>
</CsoundSynthesizer>
