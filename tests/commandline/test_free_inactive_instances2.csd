<CsTest>
description = "Test freeactive no-op under realtime && multithread"

[expect]
exit = 0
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

gival = 0

instr 1
k1 = 1
if i(k1) == 0 && gival == 1 then
   exitnow(-1)
endif

aout vco2 0.04, 440
     out aout
gival = 1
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
