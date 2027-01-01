<CsTest>
description = "classic UDO overloads cannot differ only in input array rank"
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
opcode Inspect, i, i[]i
  iValues[], iAxis xin
  xout lenarray(iValues, iAxis)
endop

opcode Inspect, i, i[][]i
  iValues[][], iAxis xin
  xout lenarray(iValues, iAxis)
endop
</CsInstruments>
<CsScore>
e
</CsScore>
</CsoundSynthesizer>
