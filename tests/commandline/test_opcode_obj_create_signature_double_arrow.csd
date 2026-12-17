<CsTest>
description = "create rejects an overload type signature containing a second arrow"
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
  obj:Opcode = create(opcoderef("run"), ":Opcode;i->a->a")
  turnoff
endin

</CsInstruments>
<CsScore>
i 1 0 0.1
e
</CsScore>
</CsoundSynthesizer>
