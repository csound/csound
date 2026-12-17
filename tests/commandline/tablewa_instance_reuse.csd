<CsTest>
description = "tablewa reinitialises its write position for each new instrument instance"

[expect]
exit = 0
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 44100
kr = 441
ksmps = 100
nchnls = 1
0dbfs = 1

instr 1
  kfirst init 1
  asig = 0.25
  kpos tablewa 1, asig, 0
  if (kfirst == 1) then
    ; p4 marks the second note. If the recycled instance kept its old
    ; write position, this note starts around 4400 instead of 0.
    if (p4 == 1 && kpos > 1000) then
      printks "tablewa did not reinitialise its write position\n", 0
      exitnowk(-1)
    endif
    kfirst = 0
  endif
endin
</CsInstruments>
<CsScore>
f1 0 8192 2 0
i1 0   0.1 0
i1 0.2 0.1 1
</CsScore>
</CsoundSynthesizer>
