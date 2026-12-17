<CsTest>
description = "run on an OpcodeDef with an inferred signature that matches no overload raises an init error"
[expect]
exit = "nonzero"
stderr = ["no overload of 'vcomb' matches type signature"]
output_excludes = ["Segmentation fault", "AddressSanitizer"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
instr 1
  values:k[] = [1, 2]
  ; The output element type is k, but vcomb only produces a.
  results:k[] = run(vcomb, lenarray(values), values, 0, 0, 100)
endin

</CsInstruments>
<CsScore>
i 1 0 0.1
e
</CsScore>
</CsoundSynthesizer>
