<CsTest>
description = "Test inactive instance deallocation"

[expect]
exit = "nonzero"
stderr = ["freeinactive is non-op with numthreads > 1 and -realtime"]

[profiles.wasm]
skip = "WASI builds disable PARCS (--num-threads)."
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-j 2 --realtime
</CsOptions>

<CsInstruments>
;
sr=44100
ksmps=1
nchnls=1
0dbfs=1

instr 1
k1 = 1
if i(k1) == 1 then
 printks "freeinactive is non-op with numthreads > 1 and -realtime\n",1
 exitnowk(1)
else
 printks "new instance\n", 1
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
