<CsTest>
description = "run on an OpcodeDef inside an oversampled UDO matches explicit create+run"
[expect]
exit = 0
output = ["oversample autocreate ok"]
output_excludes = ["INIT ERROR", "no overload", "DIFF", "Segmentation fault", "AddressSanitizer"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0 --sample-accurate
</CsOptions>
<CsInstruments>
sr = 48000
ksmps = 32
0dbfs = 1

#include "loops/libinstanced.orc"
#include "libassert.orc"

opcode Gain(x:a, g:k):a
  ; Include the inner opcode's cycle count so the comparison catches an
  ; autocreated instance whose clock did not advance on skipped cycles.
  xout x * g + lastcycle() * 0.001
endop

; Both outers run at 2x so sample-accurate note edges exercise the
; UDO clock-skip walk, which must visit autocreated instances
; (opcode_run_count / opcode_run_dataspace_acquire).
opcode OuterAuto(def:OpcodeDef):a
  oversample 2
  sig:a[] = [oscili(0.2, 220)]
  outs:a[] = run(def, 1, sig, 0.5)
  xout outs[0]
endop

opcode OuterRef(def:OpcodeDef):a
  oversample 2
  sig:a[] = [oscili(0.2, 220)]
  objs:Opcode[] = create(def, 1, "ak->a")
  outs:a[] = run(objs, sig, 0.5)
  xout outs[0]
endop

instr 1
  aAuto:a = OuterAuto(Gain)
  aRef:a = OuterRef(Gain)
  assertSameSignal(aAuto, aRef, "oversampled autocreate matches explicit")
  prints "oversample autocreate ok\n"
  turnoff
endin

</CsInstruments>
<CsScore>
i 1 0.001 0.05
e
</CsScore>
</CsoundSynthesizer>
