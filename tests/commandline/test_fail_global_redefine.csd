<CsTest>
description = "syntax error on same-scope global variable type redefinition"

[expect]
exit = "nonzero"
stderr = ["syntax error, variable 'num:i' cannot be redefined as 'num:k' in the same scope"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n
</CsOptions>
<CsInstruments>
num@global:i init 1
num@global:k init 2
instr 1
print num
endin
</CsInstruments>
<CsScore>
i1 0 1
</CsScore>
</CsoundSynthesizer>
