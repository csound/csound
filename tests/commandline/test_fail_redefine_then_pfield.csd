<CsTest>
description = "redefinition error stops before later pfield declaration"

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
  p1:i init 1
endin
</CsInstruments>
<CsScore>
i1 0 0
</CsScore>
</CsoundSynthesizer>
