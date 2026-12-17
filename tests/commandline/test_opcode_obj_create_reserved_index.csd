<CsTest>
description = "create accepts reserved numeric values as scalar and array overload indexes"
[expect]
exit = 0
output = ["scalar reserved overload index ok", "array reserved overload index ok"]
output_excludes = ["INIT ERROR", "overload must be", "Segmentation fault", "AddressSanitizer"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 1000
ksmps = 10
0dbfs = 1

instr 1
  ; 0dbfs has the reserved type R and value 1: the iiiop->i overload.
  obj:Opcode = create(opcoderef("lincos"), 0dbfs)
  result:i init obj, 0.5, 0, 10
  prints "scalar reserved overload index ok\n"
  turnoff
endin

instr 2
  objs:Opcode[] = create(opcoderef("lincos"), 2, 0dbfs)
  result0:i init objs[0], 0.5, 0, 10
  result1:i init objs[1], 0.25, 0, 10
  prints "array reserved overload index ok\n"
  turnoff
endin

</CsInstruments>
<CsScore>
i 1 0 0.1
i 2 0.1 0.1
e
</CsScore>
</CsoundSynthesizer>
