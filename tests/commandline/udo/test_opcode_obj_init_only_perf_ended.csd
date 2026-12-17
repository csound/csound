<CsTest>
description = "A later note cannot perform an init-only UDO object bound by another note"

[expect]
exit = "nonzero"
stderr_regex = ["PERF ERROR in instr 1 .*opcode object UDO instance has ended"]
output = ["init-only value: 1"]
output_excludes = ["later note performed", "AddressSanitizer", "Segmentation fault"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 1024
ksmps = 32
nchnls = 1
0dbfs = 1

opcode InitOnly(value:i):void
  prints "init-only value: %g\n", value
endop

shared@global:Opcode = create(opcoderef("InitOnly"))

instr 1
  if p4 == 1 then
    init shared, 1
  endif
  perf shared, 2
  if p4 == 2 then
    printks "later note performed\n", 0
  endif
endin
</CsInstruments>
<CsScore>
i 1 0 0.0625 1
i 1 0.125 0.0625 2
e
</CsScore>
</CsoundSynthesizer>
