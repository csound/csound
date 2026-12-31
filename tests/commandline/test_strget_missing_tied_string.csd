<CsTest>
description = "strget clears its result when a tie removes the indexed string"

[expect]
exit = 0
output = ["tie=0 text=[original]", "tie=1 text=[]"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 1024
ksmps = 32
nchnls = 1
0dbfs = 1

instr 1
  iTie tival
  ; Keep the second string's code when the new event has only one string.
  tigoto read
  iCode = p5
read:
  SText strget iCode
  prints "tie=%d text=[%s]\n", iTie, SText
endin
</CsInstruments>
<CsScore>
i 1 0 -1 "first" "original"
i 1 0.125 0.125 "new" 17
e
</CsScore>
</CsoundSynthesizer>
