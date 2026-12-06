<CsTest>
description = "swtamp mode 5 uses function tables"

[expect]
exit = 0
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d 
</CsOptions>
<CsInstruments>
sr = 44100
ksmps = 32
nchnls = 1
0dbfs = 1
gkChecks init 0
giShape ftgen 1, 0, 1025, 7, -1, 1024, 1

instr 1
  aInput diskin "fox.wav"
  wIn:swt swtanal aInput, 32, 32, 1, 2, 4, 0, 0, 1
  mode:k = 5
  wOut:swt swtamp wIn, 1.0, mode, 1.0, 1;giShape
  aout swtsynth wOut
  out aout
endin


</CsInstruments>
<CsScore>
i 1 0 1
e
</CsScore>
</CsoundSynthesizer>
