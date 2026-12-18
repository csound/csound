<CsTest>
description = "syntax error on same-scope typed array subtype redefinition"

[expect]
exit = "nonzero"
stderr = ["syntax error, variable 'foo:i[]' cannot be redefined as 'foo:k[]' in the same scope"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n
</CsOptions>
<CsInstruments>
instr 1
  foo:i[] init 2
  foo:k[] init 2
  print foo[0]
endin
</CsInstruments>
<CsScore>
i1 0 0
</CsScore>
</CsoundSynthesizer>
