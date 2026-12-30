<CsTest>
description = "UDO overloads cannot differ only in output array rank"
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
opcode MakeGrid():i[]
  values:i[] init 6
  xout values
endop

opcode MakeGrid():i[][]
  values:i[][] init 2, 3
  xout values
endop
</CsInstruments>
<CsScore>
e
</CsScore>
</CsoundSynthesizer>
