<CsTest>
description = "swtamp mode 5 with valid table number"

[expect]
exit = 0
stdout = ["mode5_valid"]

</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 44100
ksmps = 32
nchnls = 1
0dbfs = 1

instr 1
  aInput = 0.2
  wIn:swt swtanal aInput, 32, 32, 1, 2, 4, 0, 0, 1
  kfn init 1
  wOut:swt swtamp wIn, 1.0, 5, 1.0, int(kfn)
  aOut swtsynth wOut
  out aOut
  if k(1) == 1 then
    printf "mode5_valid\\n", 1
  endif
endin

</CsInstruments>
<CsScore>
i 1 0 0.02
e
</CsScore>
</CsoundSynthesizer>
