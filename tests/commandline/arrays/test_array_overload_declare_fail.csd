<CsTest>
description = "a UDO definition cannot change only the array rank of its declaration"
args = ["-nd", "--syntax-check-only"]

[expect]
exit = "nonzero"
stderr = ["array rank alone"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
declare ReadCell(values:i[][]):i

opcode ReadCell(values:i[]):i
  xout values[0]
endop
</CsInstruments>
<CsScore>
e
</CsScore>
</CsoundSynthesizer>
