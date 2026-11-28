<CsTest>
description = "init clears an earlier setp override on the same opcode object"

[expect]
exit = 0
output = ["reinit result: 5"]
output_excludes = ["reinit result: 10", "Segmentation fault", "AddressSanitizer"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 1000
ksmps = 10
0dbfs = 1

object@global:Opcode = create(opcoderef("lincos"))

instr 1
  x:k init 0.5
  start:k init 0
  limit:k init 10
  first:k init object, x, start, limit
  override:k init 5
  setp object, 0, override
  turnoff
endin

instr 2
  x:k init 0.5
  start:k init 0
  limit:k init 10
  second:k init object, x, start, limit
  result:k run object, x, start, limit
  printks "reinit result: %g\n", 0, result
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
