<CsTest>
description = "two forward declarations cannot introduce overloads by array rank alone"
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
declare ReadCell(values:i[]):i
</CsInstruments>
<CsScore>
e
</CsScore>
</CsoundSynthesizer>
