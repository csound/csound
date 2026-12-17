<CsTest>
description = "run on an OpcodeDef infers named type delimiters and matches explicit create"
[expect]
exit = 0
output = ["named type signature ok"]
output_excludes = ["INIT ERROR", "no overload", "mismatching arguments", "Segmentation fault", "AddressSanitizer"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 1000
ksmps = 10
0dbfs = 1

#include "libassert.orc"

instr 1
  z:Complex init 3, 4
  ; Inferred signature must be :Complex;->i, matching the explicit overload.
  inferred:i = run(real, 1, z)
  objs:Opcode[] = create(real, 1, ":Complex;->i")
  explicit:i = run(objs, z)
  assertEquals(inferred, 3)
  assertEquals(explicit, 3)
  prints "named type signature ok\n"
  turnoff
endin

</CsInstruments>
<CsScore>
i 1 0 0.1
e
</CsScore>
</CsoundSynthesizer>
