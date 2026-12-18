<CsTest>
description = "logical or rejects audio operands"

[expect]
exit = "nonzero"
stderr = ["error: logical operator '||' cannot be applied to audio signals"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
instr 1
  aSig init 0
  aOut init 0
  aOut = (aSig > 0) || (aSig < 1)
endin
</CsInstruments>
<CsScore>
i 1 0 0.02
e
</CsScore>
</CsoundSynthesizer>
