<CsTest>
description = "array run keeps a setp override across its next note's init pass"

[expect]
exit = 0
output = ["array reinit result: 10"]
output_excludes = ["array reinit result: 5", "Segmentation fault", "AddressSanitizer"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 1000
ksmps = 10
0dbfs = 1

objects@global:Opcode[] = create(opcoderef("lincos"), 1)

instr 1
  x:k[] fillarray 0.5
  start:k init 0
  limit:k init 10
  first:k[] init 1
  first run objects, x, start, limit
  override:k init 5
  setp objects[0], 0, override
  turnoff
endin

instr 2
  x:k[] fillarray 0.5
  start:k init 0
  limit:k init 10
  result:k[] init 1
  result run objects, x, start, limit
  printks "array reinit result: %g\n", 0, result[0]
  turnoff
endin
</CsInstruments>
<CsScore>
i 1 0 0.1
s
i 2 0.3 0.1
e
</CsScore>
</CsoundSynthesizer>
