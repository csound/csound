<CsTest>
description = "init(str, capacity) rejects a negative capacity"
[expect]
exit = 1
stderr = ["init: string capacity must be between 0 and 4294967294 bytes, got -1"]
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
