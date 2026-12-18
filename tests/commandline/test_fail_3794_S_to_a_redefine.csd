<CsTest>
description = "issue 3794 same-scope S then a redefinition"

[expect]
exit = "nonzero"
stderr = ["syntax error, variable 's:S' cannot be redefined as 's:a' in the same scope"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n
</CsOptions>
<CsInstruments>
instr 1
  s:S = chnget:S("foo")
  s:a = oscili:a(0.5, 440)
  out s
endin
</CsInstruments>
<CsScore>
i1 0 0.01
</CsScore>
</CsoundSynthesizer>
