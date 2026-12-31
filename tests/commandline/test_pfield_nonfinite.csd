<CsTest>
description = "passign and unschedule keep numeric NaN and infinity distinct from string p-fields"
[expect]
exit = 0
output = ["numeric fields passed", "mixed fields passed"]
output_excludes = ["cancelled note played"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 1000
ksmps = 10
nchnls = 1
0dbfs = 1

instr 1
  iInf = exp(1000)
  iNan = sqrt(-1)
  schedule 2, 0, .01, iNan, iInf
  schedule 3, 0, .01, iInf, "hello"
  schedule 4, .1, .01, iInf, "cancel"
  unschedule 4, .1, .01, iInf, "cancel"
endin

instr 2
  SNan, SInf passign 4, 5
  if strindex(SNan, "nan") < 0 || strindex(SInf, "inf") < 0 then
    exitnow -1
  endif
  prints "numeric fields passed\n"
endin

instr 3
  SInf, SText passign 4, 5
  if strindex(SInf, "inf") < 0 || strcmp(SText, "hello") != 0 then
    exitnow -1
  endif
  prints "mixed fields passed\n"
endin

instr 4
  prints "cancelled note played\n"
  exitnow -1
endin
</CsInstruments>
<CsScore>
i 1 0 .01
f 0 .2
</CsScore>
</CsoundSynthesizer>
