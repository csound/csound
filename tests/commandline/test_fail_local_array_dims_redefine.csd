<CsTest>
description = "syntax error on same-scope typed array dimension redefinition"

[expect]
exit = "nonzero"
stderr = ["syntax error, variable 'foo:i[]' cannot be redefined as 'foo:i[][]' in the same scope"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n
</CsOptions>
<CsInstruments>
instr 1
  foo:i[] init 2
  foo:i[][] init 2, 2
  print foo[0][0]
endin
</CsInstruments>
<CsScore>
i1 0 0
</CsScore>
</CsoundSynthesizer>
