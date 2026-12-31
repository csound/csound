<CsTest>
description = "Test inactive instance deallocation"

[expect]
exit = 0
</CsTest>
<CsoundSynthesizer>

<CsInstruments>
;
sr=44100
ksmps=1
nchnls=1
0dbfs=1

instr 1
k1 = 1
if i(k1) == 1 then
 printks "error: re-used instance\n",1
 exitnowk(-1)
else
 printks "ok: new instance\n", 1
endif
aout vco2 0.04, 440
     out aout
endin

instr 2
 freeinactive()
endin

</CsInstruments>

<CsScore>
i1  0 0.5
i2  1 0
i1  1.5 0.5
e
</CsScore>

</CsoundSynthesizer>
