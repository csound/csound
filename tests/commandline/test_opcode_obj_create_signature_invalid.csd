<CsTest>
description = "create with a malformed overload type signature raises an init error"
[expect]
exit = "nonzero"
stderr = ["invalid opcode overload type signature"]
output_excludes = ["Segmentation fault", "AddressSanitizer"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
instr 1
  obj:Opcode = create(lincos, "kkk")
  turnoff
endin

</CsInstruments>
<CsScore>
i 1 0 0.1
e
</CsScore>
</CsoundSynthesizer>
