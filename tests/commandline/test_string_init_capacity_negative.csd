<CsTest>
description = "init(str, capacity) rejects a negative capacity"
[expect]
exit = 1
stderr = ["init: invalid string capacity"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 1000
ksmps = 10
instr 1
  Sbad = init("", -1)
endin
</CsInstruments>
<CsScore>
i 1 0 0.01
e
</CsScore>
</CsoundSynthesizer>
