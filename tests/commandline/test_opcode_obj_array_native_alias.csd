<CsTest>
description = "an Opcode array may hold the same native object twice"

[expect]
exit = 0
output = ["shared native results: 2 3"]
output_excludes = ["not initialised", "Segmentation fault", "AddressSanitizer"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 1000
ksmps = 10

instr 1
  shared:Opcode = create(opcoderef("sqrt"))
  objects:Opcode[] = [shared, shared]
  inputs:i[] fillarray 4, 9
  outputs:i[] init 2
  printed:k init 0
  outputs run objects, inputs
  if printed == 0 then
    printks "shared native results: %g %g\n", 0, outputs[0], outputs[1]
    printed = 1
  endif
endin
</CsInstruments>
<CsScore>
i 1 0 0.04
e
</CsScore>
</CsoundSynthesizer>
