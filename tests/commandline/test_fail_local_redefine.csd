<CsTest>
description = "syntax error on same-scope local variable type redefinition"

[expect]
exit = "nonzero"
stderr = ["syntax error, variable 'test:k' cannot be redefined as 'test:a' in the same scope"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n
</CsOptions>
<CsInstruments>
instr 1
test:k init 0
test:a oscili 1000, 440
out test
endin
</CsInstruments>
<CsScore>
i1 0 1
</CsScore>
</CsoundSynthesizer>
