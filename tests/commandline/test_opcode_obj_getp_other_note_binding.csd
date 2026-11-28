<CsTest>
description = "getp refuses a native Opcode output last bound by another note"

[expect]
exit = "nonzero"
stderr_regex = ["INIT ERROR in instr 2 .*opcode object is bound to another note"]
output = ["bound output: 3", "later note: 999"]
output_excludes = ["getp after binder end:", "AddressSanitizer", "Segmentation fault"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 1000
ksmps = 10

shared@global:Opcode = create(opcoderef("abs"), 4)

instr 1
  if p4 == 1 then
    value:i init shared, -3
    prints "bound output: %g\n", value
  else
    value:i = 999
    prints "later note: %g\n", value
  endif
endin

instr 2
  read:i getp shared, 0
  prints "getp after binder end: %g\n", read
endin
</CsInstruments>
<CsScore>
i 1 0 .01 1
i 1 .02 .01 0
i 2 .04 .01
e
</CsScore>
</CsoundSynthesizer>
