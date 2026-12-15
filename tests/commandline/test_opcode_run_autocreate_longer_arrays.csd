<CsTest>
description = "run on an OpcodeDef consumes only the first n elements of longer arrays"
[expect]
exit = 0
output = ["longer input 1 1.5", "longer output 1 1.5 99", "longer arrays ok"]
output_excludes = ["INIT ERROR", "no overload", "FAIL", "Segmentation fault", "AddressSanitizer"]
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

opcode GainK(x:k, g:k):k
  xout x * g
endop

instr 1
  ; input longer than n: only the first two are used
  values:k[] = [2, 3, 99]
  results:k[] = run(GainK, 2, values, 0.5)
  assertEquals(lenarray(results), 2)
  printks "longer input %g %g\n", 0, results[0], results[1]
  ; output longer than n keeps its length; only the first two are written
  outs:k[] = [0, 0, 99]
  outs = run(GainK, 2, values, 0.5)
  assertEquals(lenarray(outs), 3)
  printks "longer output %g %g %g\n", 0, outs[0], outs[1], outs[2]
  prints "longer arrays ok\n"
  turnoff
endin

</CsInstruments>
<CsScore>
i 1 0 0.2
e
</CsScore>
</CsoundSynthesizer>
