<CsTest>
description = "create with a type signature that matches no overload raises an init error"
[expect]
exit = "nonzero"
stderr = ["no overload of 'lincos' matches type signature 'kk->kk'"]
output = ["available overloads:", "kkkOP->k", "iiiop->i"]
output_excludes = ["Segmentation fault", "AddressSanitizer"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
instr 1
  obj:Opcode = create(lincos, "kk->kk")
  turnoff
endin

</CsInstruments>
<CsScore>
i 1 0 0.1
e
</CsScore>
</CsoundSynthesizer>
