<CsTest>
description = "run on an OpcodeDef creates instances and infers the overload from array element types"
[expect]
exit = 0
output = ["k outputs 1 1.5", "vcomb outputs 2"]
output_excludes = ["INIT ERROR", "no overload", "Segmentation fault", "AddressSanitizer"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 48000
ksmps = 32
0dbfs = 1

#include "loops/libinstanced.orc"
#include "libassert.orc"

opcode Gain(x:a, g:k):a
  xout x * g
endop

opcode GainK(x:k, g:k):k
  xout x * g
endop

opcode Echo(x:i):i
  xout x
endop

instr 1
  sig:a[] = [oscili(0.2, 220), oscili(0.1, 330)]
  outs:a[] = run(Gain, lenarray(sig), sig, 0.5)
  want:a = oscili(0.1, 220)
  assertSameSignal(outs[0], want, "auto-created audio instance")
  assertNotSilent(want, "auto-created audio instance")
endin

instr 2
  values:k[] = [2, 3]
  results:k[] = run(GainK, lenarray(values), values, 0.5)
  printks "k outputs %g %g\n", 0, results[0], results[1]
endin

instr 3
  ; vcomb is akxioo->a: k matches x and the two optional inputs are omitted.
  sig:a[] = [oscili(0.1, 100), oscili(0.2, 200)]
  outsig:a[] = run(vcomb, lenarray(sig), sig, 0.1, 0.01, 100)
  assertEquals(lenarray(outsig), 2)
  prints "vcomb outputs %d\n", lenarray(outsig)
endin

instr 4
  ; sr has the reserved type header R but binds as an i-rate numeric input.
  result:i = run(Echo, 1, sr)
  assertEquals(result, sr)
endin

</CsInstruments>
<CsScore>
i 1 0 0.2
i 2 0.2 0.2
i 3 0.4 0.2
i 4 0.6 0.2
e
</CsScore>
</CsoundSynthesizer>
