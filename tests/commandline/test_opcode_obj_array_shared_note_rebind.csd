<CsTest>
description = "two notes sharing an Opcode array each run with their own arguments"

[expect]
exit = 0
output = ["first note after second: 4", "second note: 3"]
output_excludes = ["first note after second: 2", "Segmentation fault", "AddressSanitizer"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 1000
ksmps = 10

objects@global:Opcode[] = create(opcoderef("sqrt"), 1, 1)

instr 1
  inputs:k[] fillarray 4
  outputs:k[] init 1
  printed:k init 0
  if timeinstk() >= 4 then
    inputs[0] = 16
  endif
  outputs run objects, inputs
  if printed == 0 && timeinstk() >= 4 then
    printks "first note after second: %g\n", 0, outputs[0]
    printed = 1
  endif
endin

instr 2
  inputs:k[] fillarray 9
  outputs:k[] init 1
  printed:k init 0
  outputs run objects, inputs
  if printed == 0 then
    printks "second note: %g\n", 0, outputs[0]
    printed = 1
  endif
endin
</CsInstruments>
<CsScore>
i 1 0 0.08
i 2 0.02 0.04
e
</CsScore>
</CsoundSynthesizer>
